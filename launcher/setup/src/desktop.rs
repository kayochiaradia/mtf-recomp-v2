//! Present CPU frames and multiplex native input, accessibility, runner updates and repaint deadlines.
//! doc: docs/dev/reference/setup-program.md#the-window
use crate::{
    appearance::Appearance,
    capture,
    engine::Failure,
    raster::{Frame, Painter},
    screen::{Action, Screen},
    view::Snapshot,
    window::Input,
};
use egui_winit::accesskit_winit;
use std::{
    num::NonZeroU32,
    path::{Path, PathBuf},
    sync::{Arc, mpsc},
    thread,
    time::Instant,
};
use winit::{
    application::ApplicationHandler,
    dpi::LogicalSize,
    event::WindowEvent,
    event_loop::{ActiveEventLoop, ControlFlow, EventLoop, EventLoopProxy},
    window::{Window, WindowId},
};

enum Event {
    Snapshot(Box<Snapshot>),
    Repaint(Instant),
    End,
    Access(accesskit_winit::Event),
    Pick(&'static str, Option<PathBuf>),
}
impl From<accesskit_winit::Event> for Event {
    fn from(e: accesskit_winit::Event) -> Self {
        Self::Access(e)
    }
}
type Surface = softbuffer::Surface<Arc<Window>, Arc<Window>>;
struct Native {
    window: Arc<Window>,
    surface: Surface,
    input: egui_winit::State,
}
struct App {
    native: Option<Native>,
    ctx: egui::Context,
    assets: Appearance,
    screen: Screen,
    painter: Painter,
    frame: Frame,
    view: Snapshot,
    tx: mpsc::Sender<Input>,
    proxy: EventLoopProxy<Event>,
    due: Option<Instant>,
    error: Option<Failure>,
    picking: bool,
}
fn io(error: impl ToString) -> Failure {
    Failure::new("io", error, 111)
}
impl App {
    fn open(&mut self, el: &ActiveEventLoop) -> Result<(), Failure> {
        let window = Arc::new(
            el.create_window(
                Window::default_attributes()
                    .with_visible(false)
                    .with_title(&self.view.app)
                    .with_inner_size(LogicalSize::new(1100, 700))
                    .with_min_inner_size(LogicalSize::new(960, 600))
                    .with_window_icon(Some(self.assets.icon.clone())),
            )
            .map_err(io)?,
        );
        let context = softbuffer::Context::new(window.clone()).map_err(io)?;
        let surface = Surface::new(&context, window.clone()).map_err(io)?;
        let mut input = egui_winit::State::new(
            self.ctx.clone(),
            egui::ViewportId::ROOT,
            &window,
            Some(window.scale_factor() as f32),
            None,
            Some(4096),
        );
        input.init_accesskit(el, &window, self.proxy.clone());
        window.set_visible(true);
        window.request_redraw();
        self.native = Some(Native { window, surface, input });
        Ok(())
    }
    fn send(&self, id: &str, value: String) {
        let _ = self.tx.send(Input::Action(id.into(), value));
    }
    fn redraw(&mut self, el: &ActiveEventLoop) -> Result<(), Failure> {
        let Some(n) = self.native.as_mut() else { return Ok(()) };
        let size = n.window.inner_size();
        let (Some(w), Some(h)) = (NonZeroU32::new(size.width), NonZeroU32::new(size.height)) else { return Ok(()) };
        let input = n.input.take_egui_input(&n.window);
        let mut act = None;
        let mut out = self.ctx.run_ui(input, |ui| {
            let had_popup = egui::Popup::is_any_open(ui.ctx());
            act = self.screen.draw(ui, &self.view, &self.assets);
            if ui.input(|i| i.key_pressed(egui::Key::Escape)) && !had_popup && !egui::Popup::is_any_open(ui.ctx()) {
                act = Some((if self.view.page == "confirm" { "resume" } else { "close" }, String::new()));
            }
        });
        if self.frame.width != size.width as usize || self.frame.height != size.height as usize {
            self.frame.resize(size.width as usize, size.height as usize);
            n.surface.resize(w, h).map_err(io)?;
        }
        capture::paint(&self.ctx, &mut self.painter, &mut self.frame, &mut out);
        let mut buf = n.surface.buffer_mut().map_err(io)?;
        buf.copy_from_slice(&self.frame.pixels);
        buf.present().map_err(io)?;
        n.input.handle_platform_output_with_event_loop(&n.window, el, out.platform_output);
        if let Some(act) = act {
            self.action(act)?;
        }
        Ok(())
    }
    fn action(&mut self, (id, value): Action) -> Result<(), Failure> {
        match id {
            "file" | "folder" if !self.picking => {
                self.picking = true;
                let proxy = self.proxy.clone();
                let target = if self.view.page == "location" { "location" } else { "game" };
                let Some(native) = &self.native else { return Ok(()) };
                let parent = native.window.clone();
                thread::spawn(move || {
                    let picker = rfd::FileDialog::new().set_parent(parent.as_ref());
                    let path = if id == "file" {
                        picker.add_filter("NUP", &["nup"]).pick_file()
                    } else {
                        picker.pick_folder()
                    };
                    let _ = proxy.send_event(Event::Pick(target, path));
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
        Ok(())
    }
    fn redraw_soon(&self) {
        if let Some(n) = &self.native {
            n.window.request_redraw();
        }
    }
}
impl ApplicationHandler<Event> for App {
    fn resumed(&mut self, el: &ActiveEventLoop) {
        if self.native.is_none()
            && let Err(e) = self.open(el)
        {
            self.error = Some(e);
            el.exit();
        }
    }
    fn user_event(&mut self, el: &ActiveEventLoop, event: Event) {
        match event {
            Event::End => el.exit(),
            Event::Snapshot(v) => {
                if self.view.lang != v.lang {
                    self.assets.language(&self.ctx, &v.lang);
                }
                if let Some(n) = &self.native
                    && self.view.app != v.app
                {
                    n.window.set_title(&v.app);
                }
                self.view = *v;
                self.redraw_soon();
            }
            Event::Repaint(t) => {
                self.due = Some(self.due.map_or(t, |d| d.min(t)));
            }
            Event::Access(e) => {
                if let Some(n) = &mut self.native {
                    match e.window_event {
                        accesskit_winit::WindowEvent::InitialTreeRequested => self.ctx.enable_accesskit(),
                        accesskit_winit::WindowEvent::ActionRequested(r) => n.input.on_accesskit_action_request(r),
                        accesskit_winit::WindowEvent::AccessibilityDeactivated => self.ctx.disable_accesskit(),
                    }
                    n.window.request_redraw();
                }
            }
            Event::Pick(id, path) => {
                self.picking = false;
                if let Some(p) = path {
                    self.send(id, p.to_string_lossy().into_owned());
                }
            }
        }
    }
    fn about_to_wait(&mut self, el: &ActiveEventLoop) {
        if let Some(t) = self.due {
            if t <= Instant::now() {
                self.due = None;
                self.redraw_soon();
            } else {
                el.set_control_flow(ControlFlow::WaitUntil(t));
                return;
            }
        }
        el.set_control_flow(ControlFlow::Wait);
    }
    fn window_event(&mut self, el: &ActiveEventLoop, _: WindowId, e: WindowEvent) {
        let Some(n) = &mut self.native else { return };
        let input = n.input.on_window_event(&n.window, &e);
        match e {
            WindowEvent::RedrawRequested => {
                if let Err(e) = self.redraw(el) {
                    self.error = Some(e);
                    el.exit();
                }
            }
            WindowEvent::CloseRequested => self.send("close", String::new()),
            WindowEvent::DroppedFile(p) if self.view.page == "copy" && !self.view.busy => {
                self.send("game", p.to_string_lossy().into_owned())
            }
            _ if input.repaint => n.window.request_redraw(),
            _ => (),
        }
    }
}
pub fn run(
    root: &Path,
    view: Snapshot,
    tx: mpsc::Sender<Input>,
    controller: impl FnOnce(Box<dyn Fn(Snapshot) -> bool + Send>) -> Result<i32, Failure> + Send + 'static,
) -> Result<i32, Failure> {
    let ctx = egui::Context::default();
    let assets = Appearance::load(&ctx, root)?;
    assets.language(&ctx, &view.lang);
    let events = EventLoop::<Event>::with_user_event().build().map_err(io)?;
    let proxy = events.create_proxy();
    let wake = proxy.clone();
    ctx.set_request_repaint_callback(move |info| {
        if let Some(t) = Instant::now().checked_add(info.delay) {
            let _ = wake.send_event(Event::Repaint(t));
        }
    });
    let mut app = App {
        native: None,
        ctx,
        assets,
        screen: Screen::default(),
        painter: Painter::default(),
        frame: Frame::new(0, 0),
        view,
        tx: tx.clone(),
        proxy: proxy.clone(),
        due: None,
        error: None,
        picking: false,
    };
    let worker = thread::spawn(move || {
        let sender = proxy.clone();
        let result = controller(Box::new(move |v| sender.send_event(Event::Snapshot(Box::new(v))).is_ok()));
        let _ = proxy.send_event(Event::End);
        result
    });
    let result = events.run_app(&mut app);
    let _ = tx.send(Input::Closed);
    let status = worker.join().map_err(|_| io("setup controller stopped"))?;
    result.map_err(io)?;
    if let Some(error) = app.error {
        return Err(error);
    }
    status
}
