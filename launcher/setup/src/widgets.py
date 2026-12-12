"""Draw Rust's localized wizard model with Tk. Only widget events travel back to the setup process.

MTF-Setup starts this private host from its embedded source. Run mtf-setup --demo welcome to inspect it.
"""

import json
import os
import queue
import sys
import threading
import tkinter as tk
import webbrowser
from pathlib import Path
from tkinter import filedialog, font, ttk


def send(action, value=""):
    print(json.dumps([action, value], ensure_ascii=False), flush=True)


def register_fonts(folder):
    """Register the packaged MTFR faces for this process before Tk chooses its fallback fonts."""
    import ctypes as c

    files = sorted(folder.glob("*.ttf")) + sorted(folder.glob("*.otf"))
    if not files:
        return
    if os.name == "nt":
        add = c.windll.gdi32.AddFontResourceExW
        for file in files:
            add(str(file), 0x10, None)
    else:
        from ctypes.util import find_library

        lib = c.CDLL(find_library("fontconfig") or "libfontconfig.so.1")
        lib.FcConfigAppFontAddFile.argtypes = [c.c_void_p, c.c_char_p]
        for file in files:
            lib.FcConfigAppFontAddFile(None, os.fsencode(file))


class Widgets:
    """The UI thread only paints, handles input and opens native pickers."""

    def __init__(self, root, package):
        self.root = root
        self.model = {}
        self.open_details = False
        self.focus_id = None
        self.palette = json.loads(os.environ["MTF_SETUP_THEME"])
        self.bg = self.palette["KEY_TEXT"]
        self.panel = "#191d23"
        self.fg = self.palette["TEXT"]
        self.dim = self.palette["DIM"]
        self.lime = self.palette["BALL"]
        self.warn = self.palette["AMBER"]
        self.root.configure(bg=self.bg)
        self.root.minsize(960, 600)
        self.root.geometry("1100x700")
        self.root.protocol("WM_DELETE_WINDOW", lambda: send("close"))
        self.root.bind("<Escape>", lambda _: send("resume" if self.model.get("page") == "confirm" else "close"))
        self.logo = None
        for file in [package / "brand/logo-48.png", package / "logo-48.png"]:
            if file.is_file():
                self.logo = tk.PhotoImage(file=file)
                self.root.iconphoto(True, self.logo)
                break
        self.has_drop = False
        try:
            self.root.tk.call("package", "require", "tkdnd")
            self.root.tk.call("tkdnd::drop_target", "register", ".", "DND_Files")
            self.root.tk.call("bind", ".", "<<Drop:DND_Files>>", self.root.register(self.drop) + " %D")
            self.has_drop = True
        except tk.TclError:
            pass  # The file and folder pickers remain available in developer Python distributions.
        self.style = ttk.Style()
        self.style.theme_use("clam")
        self.style.configure("TProgressbar", background=self.lime, troughcolor=self.bg, borderwidth=0,
                             lightcolor=self.lime, darkcolor=self.lime)
        self.family = ""
        self.root.bind_all("<FocusIn>", self.reveal_focus, add="+")
        self.root.bind_all("<MouseWheel>", self.wheel)
        self.root.bind_all("<Button-4>", lambda _: self.canvas.yview_scroll(-1, "units"))
        self.root.bind_all("<Button-5>", lambda _: self.canvas.yview_scroll(1, "units"))

    def reveal_focus(self, event):
        if not hasattr(self, "canvas") or not str(event.widget).startswith(str(self.canvas) + "."):
            return
        top = event.widget.winfo_rooty() - self.canvas.winfo_rooty()
        bottom = top + event.widget.winfo_height()
        first, last = self.canvas.yview()
        height = max(1, self.canvas.winfo_height())
        if top < 0 or bottom > height:
            shift = top if top < 0 else bottom - height
            self.canvas.yview_moveto(first + shift * (last - first) / height)

    def wheel(self, event):
        self.canvas.yview_scroll(-1 if event.delta > 0 else 1, "units")

    def drop(self, data):
        paths = self.root.tk.splitlist(data)
        if len(paths) == 1 and self.model["page"] == "copy" and not self.model["busy"]:
            send("game", paths[0])
        return "copy"

    def label(self, parent, text, size=12, color=None, bold=False, **kw):
        return tk.Label(parent, text=text, bg=parent["bg"], fg=color or self.fg, anchor="w", justify="left",
                        font=(self.family, size, "bold" if bold else "normal"), **kw)

    def button(self, parent, text, action, name, primary=False, enabled=True):
        bg = self.lime if primary else "#2a3039"
        widget = tk.Button(parent, name=name, text=text, command=action, padx=16, pady=7, bd=0,
                           bg=bg, fg=self.bg if primary else self.fg, activebackground=self.warn,
                           activeforeground=self.bg, highlightthickness=2, highlightbackground=parent["bg"],
                           highlightcolor=self.warn, disabledforeground="#79818b", takefocus=enabled,
                           state="normal" if enabled else "disabled", font=(self.family, 11, "bold"))
        widget.bind("<Return>", lambda _: widget.invoke())
        return widget

    def pick(self, folder):
        path = (filedialog.askdirectory if folder else filedialog.askopenfilename)(parent=self.root)
        if path:
            send("location" if self.model["page"] == "location" else "game", path)

    def command(self, name):
        if name == "clipboard":
            lines = [r["text"] for r in self.model["rows"]]
            self.root.clipboard_clear()
            self.root.clipboard_append("\n".join([*lines, self.model["details"]]))
        else:
            send(name)

    def details(self):
        self.open_details = not self.open_details
        send("details", "1" if self.open_details else "0")
        self.paint(self.model)

    def rail(self, main, m):
        rail = tk.Frame(main, name="rail", bg=self.panel, width=218)
        rail.pack(side="left", fill="y")
        rail.pack_propagate(False)
        if self.logo:
            tk.Label(rail, image=self.logo, bg=self.panel).pack(anchor="w", padx=22, pady=(28, 0))
        self.label(rail, m["brand"], 14, bold=True, wraplength=180).pack(fill="x", padx=22, pady=(26, 36))
        active = "progress" if m["page"] in ("confirm", "failed", "done") else m["page"]
        for key, name in m["nav"]:
            selected = key == active
            line = tk.Frame(rail, bg=rail["bg"])
            line.pack(fill="x", padx=(16, 8), pady=5)
            tk.Frame(line, width=3, bg=self.lime if selected else self.panel).pack(side="left", fill="y")
            self.label(line, name, 11, self.fg if selected else self.dim,
                       bold=selected, wraplength=171).pack(side="left", padx=9, pady=6)

    def pickers(self, panel, m):
        if m["page"] == "welcome":
            self.label(panel, m["language_label"], 11, self.dim).pack(anchor="w", pady=(18, 5))
            names = [n for _, n in m["languages"]]
            box = ttk.Combobox(panel, name="language", values=names, state="readonly", width=30)
            box.current(next(i for i, pair in enumerate(m["languages"]) if pair[0] == m["lang"]))
            box.pack(anchor="w", ipady=4)
            box.bind("<<ComboboxSelected>>", lambda _: send("language", m["languages"][box.current()][0]))
        elif m["page"] in ("copy", "location"):
            if m["page"] == "copy" and self.has_drop:
                self.label(panel, m["drop"], 11, self.dim, wraplength=595).pack(anchor="w", pady=(10, 0))
            buttons = tk.Frame(panel, bg=self.bg)
            buttons.pack(anchor="w", pady=(18, 4))
            if m["page"] == "copy":
                self.button(buttons, m["file"], lambda: self.pick(False), "file",
                            enabled=not m["busy"]).pack(side="left", padx=(0, 8))
            self.button(buttons, m["folder"], lambda: self.pick(True), "folder",
                        enabled=not m["busy"]).pack(side="left")

    def offers(self, panel, m):
        for offer in m["offers"]:
            box = tk.Frame(panel, bg=self.panel, padx=14, pady=8)
            box.pack(fill="x", pady=(0, 10))
            self.label(box, offer["id"].upper(), 13, self.lime, bold=True).pack(anchor="w")
            name = offer["id"]
            selected = tk.BooleanVar(box, value=offer["checked"])
            check = tk.Checkbutton(box, name=name, variable=selected, text=offer["caption"], anchor="w", justify="left",
                                   wraplength=570, command=lambda n=name: send("toggle", n),
                                   bg=self.panel, fg=self.fg, activebackground=self.panel, activeforeground=self.lime,
                                   selectcolor=self.bg, highlightcolor=self.warn, font=(self.family, 11))
            check.selection = selected  # Keep the Tcl variable alive while this widget exists.
            check.pack(fill="x", pady=3)
            self.label(box, " · ".join(offer["files"]), 9, self.dim, wraplength=575).pack(fill="x", pady=2)
            if offer["url"].startswith("https://"):
                self.button(box, offer["license"], lambda url=offer["url"]: webbrowser.open(url),
                            "license").pack(anchor="w")

    def paint(self, m):
        page = m["page"]
        same_page = self.model.get("page") == page
        old_focus = self.root.focus_get()
        focus_path = str(old_focus) if old_focus and same_page else ""
        scroll = self.canvas.yview()[0] if same_page and hasattr(self, "canvas") else 0
        self.model = m
        self.root.title(m["app"])
        family = {"ko": "MTFR Sans KR", "zh-Hans": "MTFR Sans SC", "zh-Hant": "MTFR Sans TC"}.get(m["lang"],
                                                                                                 "MTFR Sans")
        self.family = family if family in font.families() else font.nametofont("TkDefaultFont").actual("family")
        for child in self.root.winfo_children():
            child.destroy()
        main = tk.Frame(self.root, name="main", bg=self.bg)
        main.pack(fill="both", expand=True)
        self.rail(main, m)
        right = tk.Frame(main, name="right", bg=self.bg, padx=26, pady=18)
        right.pack(side="left", fill="both", expand=True)
        self.label(right, m["title"], 23, bold=True, wraplength=640).pack(anchor="w", pady=(14, 20))
        foot = tk.Frame(right, name="footer", bg=self.bg)
        foot.pack(side="bottom", fill="x", pady=(12, 0))
        for i, item in enumerate(m["buttons"]):
            name = item["id"]
            self.button(foot, item["text"], lambda n=name: self.command(n), name,
                        primary=i == len(m["buttons"]) - 1, enabled=item["on"]).pack(
                            side="right" if i == len(m["buttons"]) - 1 else "left")
        self.canvas = tk.Canvas(right, name="scroll", bg=self.bg, bd=0, highlightthickness=0)
        self.canvas.pack(side="left", fill="both", expand=True)
        bar = ttk.Scrollbar(right, orient="vertical", command=self.canvas.yview)
        def resized(first, last):
            if float(first) <= 0 and float(last) >= 1:
                bar.pack_forget()
            else:
                bar.pack(side="right", fill="y")
            bar.set(first, last)
        self.canvas.configure(yscrollcommand=resized)
        panel = tk.Frame(self.canvas, name="page", bg=self.bg)
        win = self.canvas.create_window(0, 0, window=panel, anchor="nw")
        self.canvas.bind("<Configure>", lambda e: self.canvas.itemconfig(win, width=e.width))
        panel.bind("<Configure>", lambda _: self.canvas.configure(scrollregion=self.canvas.bbox("all")))
        if page == "progress":
            self.label(panel, f"{m['fraction']:.0%}", 30, self.lime, bold=True).pack(anchor="w")
            ttk.Progressbar(panel, value=100*m["fraction"]).pack(fill="x", ipady=2, pady=(4, 18))
        for row in m["rows"]:
            kind = row["kind"]
            color = {"success": self.lime, "warning": self.warn, "error": self.warn, "time": self.dim}.get(kind)
            self.label(panel, row["text"], 14 if kind in ("metric", "subhead") else 12, color,
                       bold=kind in ("metric", "subhead", "success"), wraplength=610).pack(fill="x", pady=(4, 10))
        self.pickers(panel, m)
        if page == "engines":
            self.offers(panel, m)
        if page in ("progress", "failed"):
            self.button(panel, m["details_label"], self.details, "details").pack(anchor="w", pady=8)
            if self.open_details:
                self.label(panel, m["log"] + "\n" + m["details"], 10, self.dim, wraplength=580).pack(fill="x")
        self.root.update_idletasks()
        self.canvas.yview_moveto(scroll)
        if focus_path:
            try:
                self.root.nametowidget(focus_path).focus_set()
            except KeyError:
                pass
        if not same_page:
            self.root.tk.call("focus", self.root.tk.call("tk_focusNext", self.root._w))


def main():
    package = Path(sys.argv[1])
    register_fonts(package / "fonts")
    if os.name == "nt":
        import ctypes
        ctypes.windll.user32.SetProcessDPIAware()
    root = tk.Tk()
    window = Widgets(root, package)
    capture = os.getenv("MTF_SETUP_CAPTURE") if "--demo" in sys.argv else None
    if capture:
        root.overrideredirect(True)
        root.tk.call("tk", "scaling", 4 / 3)
        root.option_add("*insertOffTime", 0)
        root.attributes("-alpha", 0)
        root.geometry("1280x800+0+0")
    lines = queue.Queue()
    def receive():
        for line in sys.stdin:
            lines.put(json.loads(line))
        lines.put(None)
    threading.Thread(target=receive, daemon=True).start()

    def save_capture():
        from PIL import ImageGrab
        root.focus_set()  # Captures use a fixed neutral focus, independent of foreground activation.
        root.update()
        image = ImageGrab.grab(window=root.winfo_id())
        if image.size != (1280, 800) or image.getextrema()[0][0] == image.getextrema()[0][1]:
            raise RuntimeError("Tk returned an empty client image")
        image.save(capture)
        send("close")

    def poll():
        while not lines.empty():
            m = lines.get_nowait()
            if m is None:
                root.destroy()
                return
            window.paint(m)
            if capture:
                root.after(200, save_capture)
        root.after(35, poll)
    def failed(exc, value, trace):
        import traceback
        traceback.print_exception(exc, value, trace)
        root.quit()
        window.failed = True
    root.report_callback_exception = failed
    root.after(0, poll)
    root.mainloop()
    return int(getattr(window, "failed", False))


if __name__ == "__main__":
    sys.exit(main())
