//! Firmware upload against a fake piano that loses one data frame.

use std::sync::{Arc, Mutex};
use std::time::Duration;

use piano_protocol::codec::{encode_frame, Decoder};
use piano_core::ota::{upload_firmware, OtaError, OtaOptions};
use piano_protocol::protocol::*;
use piano_core::transport::{TransportKind, TransportLink};
use piano_core::{LinkError, PianoClient};
use sha2::{Digest, Sha256};
use tokio::sync::mpsc;

#[derive(Default)]
struct FakeState {
    image: Vec<u8>,
    expected_size: usize,
    expected_sha256: Vec<u8>,
    data_frame_count: u32,
    is_done: bool,
}

struct FakePiano {
    state: Arc<Mutex<FakeState>>,
}

fn nack(seq: u16, error_code: u8, detail: u32) -> Vec<u8> {
    let mut body = vec![error_code];
    body.extend_from_slice(&detail.to_le_bytes());
    body.extend_from_slice(b"fake");
    encode_frame(PROTO_CMD_NACK, seq, &body).unwrap()
}

/// Starts a fake piano; `lose_data_frame` is the n-th OTA_DATA (1-based)
/// that vanishes without a reply. `refuse_begin` NACKs OTA_BEGIN.
fn start_fake(lose_data_frame: u32, refuse_begin: bool) -> (PianoClient, FakePiano) {
    let (to_piano, mut piano_rx) = mpsc::channel::<Vec<u8>>(64);
    let (piano_tx, from_piano) = mpsc::channel::<Vec<u8>>(64);
    let state = Arc::new(Mutex::new(FakeState::default()));
    let fake_state = state.clone();

    tokio::spawn(async move {
        let mut decoder = Decoder::new();
        while let Some(bytes) = piano_rx.recv().await {
            for frame in decoder.push_bytes(&bytes) {
                let reply = {
                    let mut state = fake_state.lock().unwrap();
                    match frame.frame_type {
                        PROTO_CMD_OTA_BEGIN if refuse_begin => Some(nack(frame.seq, PROTO_ERROR_NOT_ALLOWED, 0)),
                        PROTO_CMD_OTA_BEGIN => {
                            state.expected_size = u32::from_le_bytes(frame.body[0..4].try_into().unwrap()) as usize;
                            state.expected_sha256 = frame.body[4..36].to_vec();
                            state.image.clear();
                            Some(encode_frame(PROTO_CMD_ACK, frame.seq, &[]).unwrap())
                        }
                        PROTO_CMD_OTA_DATA => {
                            state.data_frame_count += 1;
                            let offset = u32::from_le_bytes(frame.body[0..4].try_into().unwrap()) as usize;
                            if state.data_frame_count == lose_data_frame {
                                None
                            } else if offset != state.image.len() {
                                Some(nack(frame.seq, PROTO_ERROR_OTA_WRONG_OFFSET, state.image.len() as u32))
                            } else {
                                state.image.extend_from_slice(&frame.body[4..]);
                                Some(encode_frame(PROTO_CMD_ACK, frame.seq, &[]).unwrap())
                            }
                        }
                        PROTO_CMD_OTA_END => {
                            let sha256 = Sha256::digest(&state.image).to_vec();
                            if state.image.len() == state.expected_size && sha256 == state.expected_sha256 {
                                state.is_done = true;
                                Some(encode_frame(PROTO_CMD_ACK, frame.seq, &[]).unwrap())
                            } else {
                                Some(nack(frame.seq, PROTO_ERROR_OTA_FAILED, 0))
                            }
                        }
                        _ => Some(encode_frame(PROTO_CMD_ACK, frame.seq, &[]).unwrap()),
                    }
                };
                if let Some(wire) = reply {
                    if piano_tx.send(wire).await.is_err() {
                        return;
                    }
                }
            }
        }
    });
    let client = PianoClient::start(TransportLink { kind: TransportKind::UsbSerial, to_piano, from_piano });
    (client, FakePiano { state })
}

fn test_image(len: usize) -> Vec<u8> {
    let mut image: Vec<u8> = (0..len).map(|i| (i * 31 % 251) as u8).collect();
    image[0] = 0xE9;
    image
}

fn fast_options() -> OtaOptions {
    OtaOptions { reply_timeout: Duration::from_millis(200), ..OtaOptions::default() }
}

#[tokio::test]
async fn upload_survives_a_lost_frame() {
    let (client, fake) = start_fake(5, false);
    let image = test_image(25_500);
    let mut last_progress = None;
    upload_firmware(&client, &image, &fast_options(), |progress| last_progress = Some(progress)).await.unwrap();

    let state = fake.state.lock().unwrap();
    assert!(state.is_done);
    assert_eq!(state.image, image);
    let progress = last_progress.unwrap();
    assert_eq!(progress.sent_bytes as usize, image.len());
    assert!(progress.resend_count >= 1);
}

#[tokio::test]
async fn upload_without_loss_needs_no_resend() {
    let (client, fake) = start_fake(0, false);
    let image = test_image(10_001);
    let mut resends = 99;
    upload_firmware(&client, &image, &fast_options(), |progress| resends = progress.resend_count).await.unwrap();
    assert_eq!(resends, 0);
    assert_eq!(fake.state.lock().unwrap().image, image);
}

#[tokio::test]
async fn refused_begin_is_an_error() {
    let (client, _fake) = start_fake(0, true);
    let result = upload_firmware(&client, &test_image(2000), &fast_options(), |_| {}).await;
    match result {
        Err(OtaError::Link(LinkError::Nack(nack))) => assert_eq!(nack.error_code, PROTO_ERROR_NOT_ALLOWED),
        other => panic!("expected a NACK, got {other:?}"),
    }
}

#[tokio::test]
async fn not_an_image_is_refused_before_sending() {
    let (client, fake) = start_fake(0, false);
    let result = upload_firmware(&client, &[0u8; 100], &fast_options(), |_| {}).await;
    assert!(matches!(result, Err(OtaError::NotAnImage)));
    assert_eq!(fake.state.lock().unwrap().data_frame_count, 0);
}
