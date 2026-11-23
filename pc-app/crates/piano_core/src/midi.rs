//! USB MIDI monitor: listens to a MIDI input (e.g. the piano's USB MIDI) to
//! check the MIDI path on its own. Every message goes to the UI and to the
//! take recorder, if one is running.

use std::sync::{Arc, Mutex};

use anyhow::{anyhow, Result};

use crate::events::{self, MidiMessage, SharedSink};

const MIDI_CLIENT_NAME: &str = "Piano64 app";

/// Gets every MIDI message as it comes (take recorder).
pub trait MidiWatcher: Send + Sync + 'static {
    fn on_midi(&self, time_us: u64, bytes: &[u8]);
}

pub fn list_inputs() -> Result<Vec<String>> {
    let input = midir::MidiInput::new(MIDI_CLIENT_NAME)?;
    Ok(input.ports().iter().filter_map(|port| input.port_name(port).ok()).collect())
}

#[derive(Default)]
pub struct MidiMonitor {
    connection: Mutex<Option<midir::MidiInputConnection<()>>>,
    watchers: Arc<Mutex<Vec<Arc<dyn MidiWatcher>>>>,
}

impl MidiMonitor {
    pub fn add_watcher(&self, watcher: Arc<dyn MidiWatcher>) {
        self.watchers.lock().unwrap().push(watcher);
    }

    pub fn open(&self, input_name: &str, sink: SharedSink) -> Result<()> {
        let mut input = midir::MidiInput::new(MIDI_CLIENT_NAME)?;
        input.ignore(midir::Ignore::None);
        let port = input
            .ports()
            .into_iter()
            .find(|port| input.port_name(port).map(|name| name == input_name).unwrap_or(false))
            .ok_or_else(|| anyhow!("MIDI input {input_name} not found"))?;
        let watchers = self.watchers.clone();
        let connection = input
            .connect(
                &port,
                "piano64-monitor",
                move |time_us, bytes, _| {
                    for watcher in watchers.lock().unwrap().iter() {
                        watcher.on_midi(time_us, bytes);
                    }
                    events::emit(&sink, events::MIDI_MESSAGE, &MidiMessage { time_us, bytes: bytes.to_vec() });
                },
                (),
            )
            .map_err(|error| anyhow!("cannot open MIDI input: {error}"))?;
        *self.connection.lock().unwrap() = Some(connection);
        Ok(())
    }

    pub fn close(&self) {
        *self.connection.lock().unwrap() = None;
    }
}
