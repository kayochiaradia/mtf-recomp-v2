//! The wizard in the shared window (`mtf_ui::desktop`): shows the controller's snapshots, sends it the player's
//! actions, and asks for files and folders without stopping either.
//! doc: docs/dev/reference/setup-program.md#the-window
use crate::{
    engine::Failure,
    screen::{Action, Screen},
    view::Snapshot,
    window::Input,
};
use mtf_ui::{
    appearance::Appearance,
    desktop::{self, Client, Sender, Window},
};
use std::{
    path::{Path, PathBuf},
    sync::{Arc, mpsc},
    thread,
};

enum Message {
    Snapshot(Box<Snapshot>),
    End,
    Pick(&'static str, Option<PathBuf>),
}
struct Wizard {
    screen: Screen,
    view: Snapshot,
    tx: mpsc::Sender<Input>,
    sender: Sender<Message>,
    picking: bool,
    ended: bool,
}
impl Wizard {
    fn send(&self, id: &str, value: String) {
        let _ = self.tx.send(Input::Action(id.into(), value));
    }
    fn action(&mut self, (id, value): Action, window: &Arc<Window>) {
        match id {
            "file" | "folder" | "location" if !self.picking => {
                self.picking = true;
                let sender = self.sender.clone();
                let parent = window.clone();
                thread::spawn(move || {
                    let picker = rfd::FileDialog::new().set_parent(parent.as_ref());
                    let path = if id == "file" {
                        picker.add_filter("NUP", &["nup"]).pick_file()
                    } else {
                        picker.pick_folder()
                    };
                    sender.send(Message::Pick(if id == "location" { "location" } else { "game" }, path));
                });
            }
            "clipboard" => {
                let rows = self
                    .view
                    .rows
                    .iter()
                    .map(|r| r.text.as_str())
                    .chain([self.view.log.as_str(), self.view.details.as_str()])
                    .collect::<Vec<_>>()
                    .join("\n");
                self.send("clipboard", rows);
            }
            _ => self.send(id, value),
        }
    }
}
impl Client for Wizard {
    type Message = Message;
    fn title(&self) -> String {
        self.view.app.clone()
    }
    fn language(&self) -> String {
        self.view.lang.clone()
    }
    fn draw(&mut self, ui: &mut egui::Ui, assets: &Appearance, window: &Arc<Window>) {
        let had_popup = egui::Popup::is_any_open(ui.ctx());
        let mut act = self.screen.draw(ui, &self.view, assets);
        if ui.input(|i| i.key_pressed(egui::Key::Escape)) && !had_popup && !egui::Popup::is_any_open(ui.ctx()) {
            act = Some((if self.view.page == "confirm" { "resume" } else { "close" }, String::new()));
        }
        if let Some(act) = act {
            self.action(act, window);
        }
    }
    fn message(&mut self, message: Message) {
        match message {
            Message::End => self.ended = true,
            Message::Snapshot(v) => self.view = *v,
            Message::Pick(id, path) => {
                self.picking = false;
                if let Some(p) = path {
                    self.send(id, p.to_string_lossy().into_owned());
                }
            }
        }
    }
    fn close(&mut self) {
        self.send("close", String::new());
    }
    fn dropped(&mut self, path: PathBuf) {
        if self.view.page == "prepare" && !self.view.busy {
            self.send("game", path.to_string_lossy().into_owned());
        }
    }
    fn finished(&self) -> bool {
        self.ended
    }
}

type Controller = thread::JoinHandle<Result<i32, Failure>>;

pub fn run(
    root: &Path,
    view: Snapshot,
    tx: mpsc::Sender<Input>,
    controller: impl FnOnce(Box<dyn Fn(Snapshot) -> bool + Send>) -> Result<i32, Failure> + Send + 'static,
) -> Result<i32, Failure> {
    let mut worker: Option<Controller> = None;
    let actions = tx.clone();
    let result = desktop::run(root, |sender| {
        let snapshots = sender.clone();
        let end = sender.clone();
        worker = Some(thread::spawn(move || {
            let result = controller(Box::new(move |v| snapshots.send(Message::Snapshot(Box::new(v)))));
            end.send(Message::End);
            result
        }));
        Wizard { screen: Screen::default(), view, tx: actions, sender, picking: false, ended: false }
    });
    let _ = tx.send(Input::Closed);
    let status = worker.map(thread::JoinHandle::join);
    result?;
    match status {
        Some(Ok(status)) => status,
        _ => Err(Failure::new("io", "setup controller stopped", 111)),
    }
}
