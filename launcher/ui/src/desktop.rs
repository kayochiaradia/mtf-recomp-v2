//! One native window over a [`Client`]: presents its CPU frames and hands it input, accessibility requests, messages
//! from its own threads and repaint deadlines. An idle window waits for the system and costs nothing.
//! doc: docs/dev/reference/launcher.md#the-shared-look
use crate::{
    Error,
    appearance::Appearance,
    picture,
    raster::{Frame, Painter},
    system,
};
use egui_winit::accesskit_winit;
use std::{
    num::NonZeroU32,
    path::{Path, PathBuf},
    sync::Arc,
    time::Instant,
};
pub use winit::window::Window;
use winit::{
    application::ApplicationHandler,
    dpi::LogicalSize,
    event::WindowEvent,
    event_loop::{ActiveEventLoop, ControlFlow, EventLoop, EventLoopProxy},
    window::WindowId,
};

/// The program behind the window.
pub trait Client {
    /// What its threads send it ([`Sender`]).
    type Message: Send + 'static;
    fn title(&self) -> String;
    /// The interface language (`assets/strings/languages.tsv`), which chooses the fonts.
    fn language(&self) -> String;
    /// Draws a frame and does what the player asked in it. `window` is the parent for system dialogs.
    fn draw(&mut self, ui: &mut egui::Ui, assets: &Appearance, window: &Arc<Window>);
    fn message(&mut self, message: Self::Message);
    /// The player closed the window: the client decides ([`Client::finished`]).
    fn close(&mut self);
    fn dropped(&mut self, _: PathBuf) {}
    /// Asked after every event: true ends the window.
    fn finished(&self) -> bool;
    /// Asked after every event: false hides the window (it comes back in front when true again).
    fn visible(&self) -> bool {
        true
    }
}

enum Event<M> {
    Client(M),
    Repaint(Instant),
    Access(accesskit_winit::Event),
}
impl<M> From<accesskit_winit::Event> for Event<M> {
    fn from(e: accesskit_winit::Event) -> Self {
        Self::Access(e)
    }
}

/// Sends messages to the window's client from any thread.
pub struct Sender<M: 'static>(EventLoopProxy<Event<M>>);
impl<M> Clone for Sender<M> {
    fn clone(&self) -> Self {
        Self(self.0.clone())
    }
}
impl<M> Sender<M> {
    /// False when the window has ended.
    pub fn send(&self, message: M) -> bool {
        self.0.send_event(Event::Client(message)).is_ok()
    }
}

type Surface = softbuffer::Surface<Arc<Window>, Arc<Window>>;
struct Native {
    window: Arc<Window>,
    surface: Surface,
    input: egui_winit::State,
}
struct App<C: Client> {
    client: C,
    native: Option<Native>,
    ctx: egui::Context,
    assets: Appearance,
    painter: Painter,
    frame: Frame,
    proxy: EventLoopProxy<Event<C::Message>>,
    due: Option<Instant>,
    error: Option<Error>,
    title: String,
    language: String,
    visible: bool,
}
impl<C: Client> App<C> {
    fn open(&mut self, el: &ActiveEventLoop) -> Result<(), Error> {
        let window = Arc::new(
            el.create_window(
                Window::default_attributes()
                    .with_visible(false)
                    .with_title(&self.title)
                    .with_inner_size(LogicalSize::new(1100, 700))
                    .with_min_inner_size(LogicalSize::new(960, 600))
                    .with_window_icon(Some(self.assets.icon.clone())),
            )
            .map_err(system)?,
        );
        let context = softbuffer::Context::new(window.clone()).map_err(system)?;
        let surface = Surface::new(&context, window.clone()).map_err(system)?;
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
    fn redraw(&mut self, el: &ActiveEventLoop) -> Result<(), Error> {
        let Some(n) = self.native.as_mut() else { return Ok(()) };
        let size = n.window.inner_size();
        let (Some(w), Some(h)) = (NonZeroU32::new(size.width), NonZeroU32::new(size.height)) else { return Ok(()) };
        let input = n.input.take_egui_input(&n.window);
        let mut out = self.ctx.run_ui(input, |ui| self.client.draw(ui, &self.assets, &n.window));
        if self.frame.width != size.width as usize || self.frame.height != size.height as usize {
            self.frame.resize(size.width as usize, size.height as usize);
            n.surface.resize(w, h).map_err(system)?;
        }
        picture::paint(&self.ctx, &mut self.painter, &mut self.frame, &mut out);
        let mut buf = n.surface.buffer_mut().map_err(system)?;
        buf.copy_from_slice(&self.frame.pixels);
        buf.present().map_err(system)?;
        n.input.handle_platform_output_with_event_loop(&n.window, el, out.platform_output);
        Ok(())
    }
    /// Brings the window in line with what the client says after an event.
    fn follow(&mut self, el: &ActiveEventLoop) {
        if self.client.finished() {
            el.exit();
            return;
        }
        let language = self.client.language();
        if language != self.language {
            self.assets.language(&self.ctx, &language);
            self.language = language;
            self.redraw_soon();
        }
        let (title, visible) = (self.client.title(), self.client.visible());
        let Some(n) = &self.native else { return };
        if title != self.title {
            n.window.set_title(&title);
            self.title = title;
        }
        if visible != self.visible {
            n.window.set_visible(visible);
            if visible {
                n.window.set_minimized(false);
                n.window.focus_window();
                n.window.request_redraw();
            }
            self.visible = visible;
        }
    }
    fn redraw_soon(&self) {
        if let Some(n) = &self.native {
            n.window.request_redraw();
        }
    }
    fn stop_on(&mut self, el: &ActiveEventLoop, result: Result<(), Error>) {
        if let Err(e) = result {
            self.error = Some(e);
            el.exit();
        }
    }
}
impl<C: Client> ApplicationHandler<Event<C::Message>> for App<C> {
    fn resumed(&mut self, el: &ActiveEventLoop) {
        if self.native.is_none() {
            let opened = self.open(el);
            self.stop_on(el, opened);
        }
    }
    fn user_event(&mut self, el: &ActiveEventLoop, event: Event<C::Message>) {
        match event {
            Event::Client(m) => {
                self.client.message(m);
                self.redraw_soon();
                self.follow(el);
            }
            Event::Repaint(t) => self.due = Some(self.due.map_or(t, |d| d.min(t))),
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
                let drawn = self.redraw(el);
                self.stop_on(el, drawn);
            }
            WindowEvent::CloseRequested => self.client.close(),
            WindowEvent::DroppedFile(p) => self.client.dropped(p),
            _ if input.repaint => n.window.request_redraw(),
            _ => return,
        }
        self.follow(el);
    }
}

/// Opens the window over the client `make` returns and runs it to its end. `root` holds `fonts/` and `brand/`.
pub fn run<C: Client>(root: &Path, make: impl FnOnce(Sender<C::Message>) -> C) -> Result<C, Error> {
    let ctx = egui::Context::default();
    let assets = Appearance::load(&ctx, root)?;
    let events = EventLoop::<Event<C::Message>>::with_user_event().build().map_err(system)?;
    let proxy = events.create_proxy();
    let wake = proxy.clone();
    ctx.set_request_repaint_callback(move |info| {
        if let Some(t) = Instant::now().checked_add(info.delay) {
            let _ = wake.send_event(Event::Repaint(t));
        }
    });
    let client = make(Sender(proxy.clone()));
    let (title, language) = (client.title(), client.language());
    assets.language(&ctx, &language);
    let mut app = App {
        client,
        native: None,
        ctx,
        assets,
        painter: Painter::default(),
        frame: Frame::new(0, 0),
        proxy,
        due: None,
        error: None,
        title,
        language,
        visible: true,
    };
    let result = events.run_app(&mut app);
    result.map_err(system)?;
    match app.error {
        Some(error) => Err(error),
        None => Ok(app.client),
    }
}
