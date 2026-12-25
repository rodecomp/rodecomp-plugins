//! The game window inside the preview takes its own mouse and keyboard input. Only what Windows cannot route between the
//! two processes' windows is done here: the wheel when Windows sends it to the focused manager instead of the window
//! under the cursor, and the keyboard focus coming back when the user clicks the manager or the preview goes away.

use std::io;

use windows_sys::Win32::Foundation::{HWND, LPARAM, LRESULT, POINT, WPARAM};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{GetFocus, IsWindowEnabled, SetFocus};
use windows_sys::Win32::UI::Shell::{DefSubclassProc, RemoveWindowSubclass, SetWindowSubclass};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    GW_CHILD, GetParent, GetWindow, IsChild, PostMessageW, WM_LBUTTONDOWN, WM_MBUTTONDOWN, WM_MOUSEWHEEL, WM_NCDESTROY,
    WM_RBUTTONDOWN, WM_SETFOCUS, WM_SHOWWINDOW, WindowFromPoint,
};

/// Both subclasses carry the container as their ID and reference data: no shared state to own.
pub(super) struct Gestures {
    container: HWND,
    parent: HWND,
}

impl Gestures {
    pub(super) fn install(container: HWND) -> io::Result<Self> {
        // SAFETY: the preview container and its parent belong to this UI thread.
        let gestures = Self { container, parent: unsafe { GetParent(container) } };
        for window in [gestures.container, gestures.parent] {
            // SAFETY: as above; Drop removes what a partial install registered.
            if unsafe { SetWindowSubclass(window, Some(subclass), container as usize, container as usize) } == 0 {
                return Err(io::Error::other(t!("preview.input")));
            }
        }
        Ok(gestures)
    }

    /// The user clicked into the game: it has the keyboard.
    pub(super) fn focused(&self) -> bool {
        // SAFETY: queries only; the game's thread shares this thread's input queue through its parent window.
        unsafe { IsChild(self.container, GetFocus()) != 0 }
    }
}

impl Drop for Gestures {
    fn drop(&mut self) {
        for window in [self.parent, self.container] {
            // SAFETY: removes precisely our registrations; a destroyed window has none and the call then fails.
            unsafe { RemoveWindowSubclass(window, Some(subclass), self.container as usize) };
        }
    }
}

// Screen coordinates on secondary monitors can be negative.
fn point(lp: LPARAM) -> POINT { POINT { x: lp as i16 as i32, y: (lp >> 16) as i16 as i32 } }

unsafe extern "system" fn subclass(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM, id: usize, container: usize) -> LRESULT {
    let container = container as HWND;
    // SAFETY: all callbacks run on the manager UI thread, which owns both windows. The game's window is only sent a
    // message without pointers.
    unsafe {
        if hwnd == container {
            match msg {
                // Hiding the focused game gives the keyboard to its parent, this STATIC, which has no use for it.
                WM_SETFOCUS => { SetFocus(GetParent(container)); return 0; }
                WM_SHOWWINDOW if wp == 0 && IsChild(container, GetFocus()) != 0 => { SetFocus(GetParent(container)); }
                _ => {}
            }
        } else {
            match msg {
                WM_LBUTTONDOWN | WM_RBUTTONDOWN | WM_MBUTTONDOWN if IsChild(container, GetFocus()) != 0 => { SetFocus(hwnd); }
                WM_MOUSEWHEEL => {
                    let game = GetWindow(container, GW_CHILD);
                    if !game.is_null() && IsWindowEnabled(game) != 0 && WindowFromPoint(point(lp)) == game {
                        PostMessageW(game, msg, wp, lp);
                        return 0;
                    }
                }
                _ => {}
            }
        }
        if msg == WM_NCDESTROY { RemoveWindowSubclass(hwnd, Some(subclass), id); }
        DefSubclassProc(hwnd, msg, wp, lp)
    }
}
