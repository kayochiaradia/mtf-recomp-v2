//! One lifetime for the runner and every tool it starts.
//! doc: docs/dev/reference/setup-program.md#runner-lifetime

use std::{
    io,
    process::{Child, Command},
};

#[cfg(windows)]
pub use mtf_launcher::setup_job::Job as Tree;

#[cfg(unix)]
pub struct Tree(u32);
#[cfg(unix)]
impl Tree {
    pub fn spawn(cmd: &mut Command) -> io::Result<(Child, Self)> {
        let child = cmd.spawn()?;
        let session = Self(child.id());
        Ok((child, session))
    }
    pub fn kill(&self) -> io::Result<()> {
        let result = Command::new("pkill").args(["-KILL", "-s", &self.0.to_string()]).status()?;
        if result.success() || result.code() == Some(1) { Ok(()) } else { Err(io::Error::other(result.to_string())) }
    }
}

pub fn spawn(cmd: &mut Command) -> io::Result<(Child, Tree)> {
    Tree::spawn(cmd)
}
