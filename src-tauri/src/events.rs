pub type Emitter =
    std::sync::Arc<dyn Fn(&str, serde_json::Value) + Send + Sync + 'static>;

pub fn noop() -> Emitter {
    std::sync::Arc::new(|_, _| {})
}

pub fn from_app(app: &tauri::AppHandle) -> Emitter {
    use tauri::Emitter as _;

    let handle = app.clone();
    std::sync::Arc::new(move |event, payload| {
        let _ = handle.emit(event, payload);
    })
}
