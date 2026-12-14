use serde::Serialize;
use tauri::AppHandle;

#[derive(Default, Serialize)]
struct Symbols {
    #[serde(skip_serializing_if = "Option::is_none")]
    information: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    success: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    warning: Option<String>,
}

#[derive(Serialize)]
pub struct SystemAppearance {
    platform: &'static str,
    symbols: Symbols,
}

#[tauri::command]
pub async fn system_appearance(app: AppHandle) -> Result<&'static SystemAppearance, String> {
    #[cfg(target_os = "macos")]
    {
        let (send, mut receive) = tauri::async_runtime::channel(1);
        app.run_on_main_thread(move || {
            let _ = send.try_send(macos::appearance());
        })
        .map_err(|error| error.to_string())?;
        receive
            .recv()
            .await
            .ok_or_else(|| "Could not read macOS system appearance.".into())
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = app;
        static APPEARANCE: SystemAppearance = SystemAppearance {
            platform: "other",
            symbols: Symbols {
                information: None,
                success: None,
                warning: None,
            },
        };
        Ok(&APPEARANCE)
    }
}

#[cfg(target_os = "macos")]
mod macos {
    use super::{Symbols, SystemAppearance};
    use std::{
        ffi::{c_char, c_void, CStr},
        sync::LazyLock,
    };

    unsafe extern "C" {
        fn renewos_system_symbols(
            context: *mut c_void,
            emit: unsafe extern "C" fn(*mut c_void, usize, *const c_char),
        );
    }

    unsafe extern "C" fn emit(context: *mut c_void, index: usize, url: *const c_char) {
        // The bridge calls back synchronously with our context and an ASCII data URL.
        let symbols = unsafe { &mut *context.cast::<Symbols>() };
        let slot = match index {
            0 => &mut symbols.information,
            1 => &mut symbols.success,
            2 => &mut symbols.warning,
            _ => unreachable!("unknown native symbol"),
        };
        *slot = Some(unsafe { CStr::from_ptr(url) }.to_str().unwrap().to_owned());
    }

    pub(super) fn appearance() -> &'static SystemAppearance {
        static APPEARANCE: LazyLock<SystemAppearance> = LazyLock::new(|| {
            let mut symbols = Symbols::default();
            // Run on the AppKit thread; no callback or pointer is retained by the bridge.
            unsafe { renewos_system_symbols(std::ptr::from_mut(&mut symbols).cast(), emit) };
            SystemAppearance {
                platform: "macos",
                symbols,
            }
        });
        &APPEARANCE
    }
}
