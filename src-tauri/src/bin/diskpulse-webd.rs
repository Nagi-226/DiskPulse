use std::time::Duration;

fn main() {
    let port = std::env::args()
        .nth(1)
        .or_else(|| std::env::var("DISKPULSE_WEB_PORT").ok())
        .and_then(|value| value.parse::<u16>().ok())
        .unwrap_or(19742);

    if let Ok(secret) = std::env::var("DISKPULSE_DESKTOP_SECRET") {
        if !secret.is_empty() {
            diskpulse_lib::web::set_desktop_secret(secret);
        }
    }
    std::env::remove_var("DISKPULSE_DESKTOP_SECRET");
    println!(
        "desktop_secret_env_present={}",
        std::env::var("DISKPULSE_DESKTOP_SECRET").is_ok()
    );

    if let Err(error) = diskpulse_lib::init_sidecar_db() {
        eprintln!("failed to initialize web DB: {error}");
    }

    let _status = match diskpulse_lib::web::start(port) {
        Ok(status) => status,
        Err(error) => {
            eprintln!("failed to start diskpulse web on 127.0.0.1:{port}: {error}");
            std::process::exit(1);
        }
    };

    println!("diskpulse web listening on http://127.0.0.1:{port}");
    loop {
        std::thread::sleep(Duration::from_secs(3600));
    }
}
