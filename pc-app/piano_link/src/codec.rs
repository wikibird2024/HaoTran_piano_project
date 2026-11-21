//! Frame = COBS(type u8 | seq u16 LE | body | crc32 LE) + 0x00 end mark.

use crate::protocol::LINK_PROTOCOL_BODY_MAX_BYTES;

const HEADER_BYTES: usize = 3;
const CRC_BYTES: usize = 4;
const FRAME_MAX_BYTES: usize = HEADER_BYTES + LINK_PROTOCOL_BODY_MAX_BYTES + CRC_BYTES;
const ENCODED_MAX_BYTES: usize = FRAME_MAX_BYTES + FRAME_MAX_BYTES / 254 + 2;
const END_MARK: u8 = 0x00;
const COBS_FULL_BLOCK: usize = 254;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Frame {
    pub frame_type: u8,
    pub seq: u16,
    pub body: Vec<u8>,
}

#[derive(Debug, thiserror::Error, PartialEq, Eq)]
pub enum CodecError {
    #[error("body is {0} bytes, more than {LINK_PROTOCOL_BODY_MAX_BYTES}")]
    BodyTooLong(usize),
}

pub fn crc32(bytes: &[u8]) -> u32 {
    crc32fast::hash(bytes)
}

/// Canonical COBS: a full 254-byte block at the very end gets no empty
/// block after it (same as the firmware and the reference description).
pub fn cobs_encode(input: &[u8]) -> Vec<u8> {
    let mut output = Vec::with_capacity(input.len() + input.len() / COBS_FULL_BLOCK + 2);
    let mut block: Vec<u8> = Vec::with_capacity(COBS_FULL_BLOCK);
    for (index, &byte) in input.iter().enumerate() {
        if byte == 0 {
            output.push((block.len() + 1) as u8);
            output.append(&mut block);
            continue;
        }
        block.push(byte);
        if block.len() == COBS_FULL_BLOCK {
            output.push(0xFF);
            output.append(&mut block);
            if index == input.len() - 1 {
                return output;
            }
        }
    }
    output.push((block.len() + 1) as u8);
    output.append(&mut block);
    output
}

pub fn cobs_decode(input: &[u8]) -> Option<Vec<u8>> {
    let mut output = Vec::with_capacity(input.len());
    let mut position = 0;
    while position < input.len() {
        let code = input[position] as usize;
        position += 1;
        if code == 0 || position + code - 1 > input.len() {
            return None;
        }
        let block = &input[position..position + code - 1];
        if block.contains(&0) {
            return None;
        }
        output.extend_from_slice(block);
        position += code - 1;
        if code != 0xFF && position < input.len() {
            output.push(0);
        }
    }
    Some(output)
}

/// A whole wire frame, with the 0x00 end mark.
pub fn encode_frame(frame_type: u8, seq: u16, body: &[u8]) -> Result<Vec<u8>, CodecError> {
    if body.len() > LINK_PROTOCOL_BODY_MAX_BYTES {
        return Err(CodecError::BodyTooLong(body.len()));
    }
    let mut raw = Vec::with_capacity(HEADER_BYTES + body.len() + CRC_BYTES);
    raw.push(frame_type);
    raw.extend_from_slice(&seq.to_le_bytes());
    raw.extend_from_slice(body);
    let crc = crc32(&raw);
    raw.extend_from_slice(&crc.to_le_bytes());
    let mut wire = cobs_encode(&raw);
    wire.push(END_MARK);
    Ok(wire)
}

/// Splits a byte stream into good frames. Bad ones are counted and dropped.
#[derive(Debug, Default)]
pub struct Decoder {
    encoded: Vec<u8>,
    is_overflow: bool,
    pub good_frame_count: u32,
    pub crc_error_count: u32,
    pub framing_error_count: u32,
}

impl Decoder {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn push(&mut self, byte: u8) -> Option<Frame> {
        if byte != END_MARK {
            if self.encoded.len() >= ENCODED_MAX_BYTES {
                self.is_overflow = true;
            } else {
                self.encoded.push(byte);
            }
            return None;
        }
        let frame = if self.is_overflow {
            self.framing_error_count += 1;
            None
        } else if self.encoded.is_empty() {
            None /* lone end mark: resync, not an error */
        } else {
            self.finish_frame()
        };
        self.encoded.clear();
        self.is_overflow = false;
        frame
    }

    pub fn push_bytes(&mut self, bytes: &[u8]) -> Vec<Frame> {
        bytes.iter().filter_map(|&byte| self.push(byte)).collect()
    }

    fn finish_frame(&mut self) -> Option<Frame> {
        let Some(raw) = cobs_decode(&self.encoded) else {
            self.framing_error_count += 1;
            return None;
        };
        if raw.len() < HEADER_BYTES + CRC_BYTES {
            self.framing_error_count += 1;
            return None;
        }
        let crc_offset = raw.len() - CRC_BYTES;
        let received_crc = u32::from_le_bytes(raw[crc_offset..].try_into().ok()?);
        if received_crc != crc32(&raw[..crc_offset]) {
            self.crc_error_count += 1;
            return None;
        }
        self.good_frame_count += 1;
        Some(Frame {
            frame_type: raw[0],
            seq: u16::from_le_bytes([raw[1], raw[2]]),
            body: raw[HEADER_BYTES..crc_offset].to_vec(),
        })
    }
}
