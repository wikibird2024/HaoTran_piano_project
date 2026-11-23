//! Firmware upload over the link (USB or BLE).
//!
//! Sends up to `window_frames` OTA_DATA frames before waiting for ACKs. On a
//! NACK "wrong offset" or a lost reply it goes back to where the piano says
//! it is, so a dropped frame costs a resend, never a broken image. The piano
//! checks the SHA-256 at the end, and the new firmware must pass its
//! self-test on the first boot or the piano goes back to the old one.

use std::collections::VecDeque;
use std::time::Duration;

use sha2::{Digest, Sha256};
use tokio::sync::oneshot;

use crate::client::{LinkError, PianoClient};
use piano_protocol::codec::Frame;
use piano_protocol::protocol::*;

const ESP_IMAGE_MAGIC: u8 = 0xE9;

#[derive(Debug, Clone)]
pub struct OtaOptions {
    pub window_frames: usize,
    pub chunk_bytes: usize,
    pub reply_timeout: Duration,
    /// The piano checks the whole image at OTA_END: give it time.
    pub end_timeout: Duration,
    pub resend_limit: u32,
}

impl Default for OtaOptions {
    fn default() -> Self {
        Self {
            window_frames: LINK_PROTOCOL_OTA_WINDOW_FRAMES,
            chunk_bytes: LINK_PROTOCOL_OTA_CHUNK_BYTES,
            reply_timeout: Duration::from_secs(5),
            end_timeout: Duration::from_secs(30),
            resend_limit: 20,
        }
    }
}

#[derive(Debug, Clone, Copy, serde::Serialize)]
pub struct OtaProgress {
    pub sent_bytes: u32,
    pub total_bytes: u32,
    pub resend_count: u32,
}

#[derive(Debug, thiserror::Error)]
pub enum OtaError {
    #[error("not an ESP32 app image (first byte must be 0xE9)")]
    NotAnImage,
    #[error("image too big for the protocol")]
    TooBig,
    #[error("gave up after {0} resends")]
    TooManyResends(u32),
    #[error(transparent)]
    Link(#[from] LinkError),
}

struct InFlight {
    offset: u32,
    len: u32,
    reply: oneshot::Receiver<Frame>,
}

/// Uploads `image` (the app .bin, not the merged one) and makes it the next
/// boot. The caller restarts the piano afterwards (`PianoClient::reboot`).
pub async fn upload_firmware(
    client: &PianoClient,
    image: &[u8],
    options: &OtaOptions,
    mut on_progress: impl FnMut(OtaProgress),
) -> Result<(), OtaError> {
    if image.first() != Some(&ESP_IMAGE_MAGIC) {
        return Err(OtaError::NotAnImage);
    }
    let total_bytes = u32::try_from(image.len()).map_err(|_| OtaError::TooBig)?;
    let sha256: [u8; 32] = Sha256::digest(image).into();

    client
        .request(PROTO_CMD_OTA_BEGIN, &ota_begin_body(total_bytes, &sha256), options.reply_timeout)
        .await?;

    let result = send_all_data(client, image, total_bytes, options, &mut on_progress).await;
    if let Err(error) = result {
        let _ = client.abort_update().await; /* leave the piano clean for the next try */
        return Err(error);
    }
    client.request(PROTO_CMD_OTA_END, &[], options.end_timeout).await?;
    Ok(())
}

async fn send_all_data(
    client: &PianoClient,
    image: &[u8],
    total_bytes: u32,
    options: &OtaOptions,
    on_progress: &mut impl FnMut(OtaProgress),
) -> Result<(), OtaError> {
    let mut acked_offset: u32 = 0;
    let mut next_offset: u32 = 0;
    let mut resend_count: u32 = 0;
    let mut in_flight: VecDeque<InFlight> = VecDeque::new();

    while acked_offset < total_bytes {
        while in_flight.len() < options.window_frames && next_offset < total_bytes {
            let end = (next_offset as usize + options.chunk_bytes).min(image.len());
            let body = ota_data_body(next_offset, &image[next_offset as usize..end]);
            let reply = client.send_request(PROTO_CMD_OTA_DATA, &body).await?;
            let len = (end - next_offset as usize) as u32;
            in_flight.push_back(InFlight { offset: next_offset, len, reply });
            next_offset += len;
        }

        let oldest = in_flight.pop_front().expect("window is never empty here");
        match PianoClient::wait_reply(oldest.reply, options.reply_timeout).await {
            Ok(_) => {
                acked_offset = oldest.offset + oldest.len;
                on_progress(OtaProgress { sent_bytes: acked_offset, total_bytes, resend_count });
            }
            Err(LinkError::Nack(nack)) if nack.error_code == PROTO_ERROR_OTA_WRONG_OFFSET => {
                /* The piano tells where it is: everything in flight is void. */
                resend_count += 1;
                acked_offset = nack.detail.min(total_bytes);
                next_offset = acked_offset;
                in_flight.clear();
            }
            Err(LinkError::Timeout) => {
                /* A lost frame or reply: go back to the last sure point. The
                   piano NACKs with the right offset if it got further. */
                resend_count += 1;
                next_offset = acked_offset;
                in_flight.clear();
            }
            Err(error) => return Err(error.into()),
        }
        if resend_count > options.resend_limit {
            return Err(OtaError::TooManyResends(resend_count));
        }
    }
    Ok(())
}
