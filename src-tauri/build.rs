use std::env;
use std::fs;
use std::path::PathBuf;

fn main() {
    let mut win_attrs = tauri_build::WindowsAttributes::new();
    let src_ico = PathBuf::from("icons/icon.ico");
    if src_ico.is_file() {
        if let Ok(out_dir) = env::var("OUT_DIR") {
            // Copy icon.ico to OUT_DIR (ASCII path) so MinGW windres succeeds even when workspace path has non-ASCII chars.
            let dst_ico = PathBuf::from(out_dir).join("icon.ico");
            if fs::copy(&src_ico, &dst_ico).is_ok() {
                win_attrs = win_attrs.window_icon_path(dst_ico);
            }
        }
    }
    let attrs = tauri_build::Attributes::new().windows_attributes(win_attrs);
    tauri_build::try_build(attrs).expect("failed to run tauri-build");
}
