//! Native After Effects General Plug-in for the Blood export commands.
//! Rust covers the AEGP ABI only. All render policy stays in the Blood tools.
use after_effects_sys::*;
use std::{
    cell::Cell,
    ffi::{CStr, CString},
    fmt::Write,
    ops::Deref,
    panic::{catch_unwind, AssertUnwindSafe},
    path::{Path, PathBuf},
    ptr,
};

const JOBS: [(&str, &str); 6] = [
    ("Blood Export...", "Blood Export.jsx"),
    ("Blood Fresh H.264...", "Blood Fresh H.264.jsx"),
    ("Blood Recut...", "Blood Recut.jsx"),
    ("Blood Work Area...", "Blood Work Area.jsx"),
    ("Blood Marker Ranges...", "Blood Marker Ranges.jsx"),
    ("Blood Local Reorder...", "Blood Local Reorder.jsx"),
];
const ERR: i32 = A_Err_GENERIC as i32;
type Outcome<T> = Result<T, A_Err>;
fn check(e: i32) -> Outcome<()> {
    if e == 0 {
        Ok(())
    } else {
        Err(e)
    }
}
fn guard(f: impl FnOnce() -> Outcome<()>) -> A_Err {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(Ok(())) => 0,
        Ok(Err(e)) => e,
        Err(_) => ERR,
    }
}

// Pair every successful acquisition with a release, including on early exits.
struct Suite<T> {
    basic: *mut SPBasicSuite,
    pointer: *const T,
    name: &'static [u8],
    version: i32,
}
impl<T> Suite<T> {
    unsafe fn acquire(basic: *mut SPBasicSuite, name: &'static [u8], v: u32) -> Outcome<Self> {
        if basic.is_null() {
            return Err(ERR);
        }
        let mut raw = ptr::null();
        let version = v as i32;
        check(((*basic).AcquireSuite.ok_or(ERR)?)(
            name.as_ptr().cast(),
            version,
            &mut raw,
        ))?;
        if raw.is_null() {
            return Err(ERR);
        }
        Ok(Self {
            basic,
            pointer: raw.cast(),
            name,
            version,
        })
    }
}
impl<T> Deref for Suite<T> {
    type Target = T;
    fn deref(&self) -> &T {
        unsafe { &*self.pointer }
    }
}
impl<T> Drop for Suite<T> {
    fn drop(&mut self) {
        unsafe {
            if let Some(f) = (*self.basic).ReleaseSuite {
                f(self.name.as_ptr().cast(), self.version);
            }
        }
    }
}

// Resolve only the resources in the signed bundle containing this entry point.
unsafe fn resources() -> Outcome<PathBuf> {
    let mut image: libc::Dl_info = std::mem::zeroed();
    if libc::dladdr((EntryPointFunc as *const ()).cast(), &mut image) == 0
        || image.dli_fname.is_null()
    {
        return Err(ERR);
    }
    let path = Path::new(CStr::from_ptr(image.dli_fname).to_str().map_err(|_| ERR)?);
    Ok(path
        .parent()
        .and_then(Path::parent)
        .ok_or(ERR)?
        .join("Resources"))
}
fn script_call(path: &Path) -> Outcome<CString> {
    let mut s = String::from("(function(){var f=new File('");
    // Encode every UTF-16 code unit. Even line breaks and quotes in folder
    // names remain data, never source code.
    for c in path.to_str().ok_or(ERR)?.encode_utf16() {
        write!(&mut s, "\\u{c:04x}").map_err(|_| ERR)?;
    }
    s.push_str("'); if(!f.exists) throw new Error('Missing Blood script.');");
    // Never allow globals left by an unrelated script to suppress the file dialogs.
    s.push_str("if(typeof BLOOD_TEST!='undefined'||typeof BLOOD_REUSE_MOVIE!='undefined'||typeof BLOOD_MARKED_RANGES!='undefined'||typeof BLOOD_FRESH_VIDEO!='undefined'||typeof BLOOD_LOCAL_REORDER!='undefined') throw new Error('Conflicting script globals.');");
    s.push_str("$.evalFile(f);})()");
    CString::new(s).map_err(|_| ERR)
}
struct Plugin {
    id: AEGP_PluginID,
    commands: Suite<AEGP_CommandSuite1>,
    util: Suite<AEGP_UtilitySuite6>,
    items: Suite<AEGP_ItemSuite9>,
    render: Suite<AEGP_RenderQueueSuite1>,
    memory: Suite<AEGP_MemorySuite1>,
    ids: [AEGP_Command; JOBS.len()],
    scripts: Vec<CString>,
    busy: Cell<bool>,
    completed: Cell<Option<(AEGP_Command, std::time::Instant)>>,
}
impl Plugin {
    unsafe fn ready(&self) -> bool {
        let mut item = ptr::null_mut();
        let mut kind = 0;
        let mut state = 0;
        let mut available = 0;
        !self.busy.get()
            && self
                .render
                .AEGP_GetRenderQueueState
                .is_some_and(|f| f(&mut state) == 0)
            && state as u32 == AEGP_RenderQueueState_STOPPED
            && self
                .util
                .AEGP_IsScriptingAvailable
                .is_some_and(|f| f(&mut available) == 0 && available != 0)
            && self
                .items
                .AEGP_GetActiveItem
                .is_some_and(|f| f(&mut item) == 0)
            && !item.is_null()
            && self
                .items
                .AEGP_GetItemType
                .is_some_and(|f| f(item, &mut kind) == 0)
            && kind as u32 == AEGP_ItemType_COMP
    }

    unsafe fn run(&self, index: usize) -> Outcome<()> {
        if self.busy.replace(true) {
            return Ok(());
        }
        struct Idle<'a>(&'a Cell<bool>);
        impl Drop for Idle<'_> {
            fn drop(&mut self) {
                self.0.set(false)
            }
        }
        let _reset = Idle(&self.busy);
        let mut error = ptr::null_mut();
        let run = self.util.AEGP_ExecuteScript.ok_or(ERR)?;
        let free = self.memory.AEGP_FreeMemHandle.ok_or(ERR)?;
        let result = run(
            self.id,
            self.scripts[index].as_ptr(),
            0,
            ptr::null_mut(),
            &mut error,
        );
        if !error.is_null() {
            free(error);
        }
        if result != 0 || !error.is_null() {
            if let Some(info) = self.util.AEGP_ReportInfo {
                info(self.id,c"Could not run Blood Encoder. Check the plug-in installation and scripting settings.".as_ptr());
            }
        }
        Ok(())
    }
}
unsafe extern "C" fn menu(
    g: AEGP_GlobalRefcon,
    _: AEGP_UpdateMenuRefcon,
    _: AEGP_WindowType,
) -> A_Err {
    guard(|| {
        let app = g.cast::<Plugin>().as_ref().ok_or(ERR)?;
        let set = if app.ready() {
            app.commands.AEGP_EnableCommand
        } else {
            app.commands.AEGP_DisableCommand
        };
        for cmd in app.ids {
            check(set.ok_or(ERR)?(cmd))?;
        }
        Ok(())
    })
}
unsafe extern "C" fn command(
    g: AEGP_GlobalRefcon,
    _: AEGP_CommandRefcon,
    cmd: AEGP_Command,
    priority: AEGP_HookPriority,
    already: A_Boolean,
    handled: *mut A_Boolean,
) -> A_Err {
    guard(|| {
        if priority != AEGP_HP_BeforeAE || already != 0 || handled.is_null() {
            return Ok(());
        }
        let app = g.cast::<Plugin>().as_ref().ok_or(ERR)?;
        if let Some(i) = app.ids.iter().position(|n| *n == cmd) {
            if std::env::var_os("BLOOD_PLUGIN_TRACE").is_some() {
                eprintln!("Blood command {cmd} priority {priority} already {already}");
            }
            *handled = 1;
            // AE may dispatch the same command twice around a synchronous
            // script. Consume the duplicate even if the dialog was cancelled.
            if app.completed.get().is_some_and(|(prior, t)| {
                prior == cmd && t.elapsed() < std::time::Duration::from_millis(250)
            }) {
                return Ok(());
            }
            if app.ready() {
                let result = app.run(i);
                app.completed.set(Some((cmd, std::time::Instant::now())));
                result?
            }
        }
        Ok(())
    })
}
unsafe extern "C" fn death(g: AEGP_GlobalRefcon, _: AEGP_DeathRefcon) -> A_Err {
    guard(|| {
        if !g.is_null() {
            drop(Box::from_raw(g.cast::<Plugin>()))
        }
        Ok(())
    })
}

// Acquire and validate every required resource before altering the host menu.
unsafe fn setup(
    basic: *mut SPBasicSuite,
    id: AEGP_PluginID,
    global: *mut AEGP_GlobalRefcon,
) -> Outcome<()> {
    if global.is_null() {
        return Err(ERR);
    }
    let dir = resources()?;
    let mut scripts = Vec::new();
    for (_, name) in JOBS {
        let f = dir.join("adobe").join(name);
        if !f.is_file() {
            return Err(ERR);
        }
        scripts.push(script_call(&f)?);
    }
    for name in ["blood-revise", "blood-encoder"] {
        if !dir.join("bin").join(name).is_file() {
            return Err(ERR);
        }
    }
    let reg = Suite::<AEGP_RegisterSuite5>::acquire(
        basic,
        kAEGPRegisterSuite,
        kAEGPRegisterSuiteVersion5,
    )?;
    let mut app = Box::new(Plugin {
        id,
        commands: Suite::acquire(basic, kAEGPCommandSuite, kAEGPCommandSuiteVersion1)?,
        util: Suite::acquire(basic, kAEGPUtilitySuite, kAEGPUtilitySuiteVersion6)?,
        items: Suite::acquire(basic, kAEGPItemSuite, kAEGPItemSuiteVersion9)?,
        render: Suite::acquire(basic, kAEGPRenderQueueSuite, kAEGPRenderQueueSuiteVersion1)?,
        memory: Suite::acquire(basic, kAEGPMemorySuite, kAEGPMemorySuiteVersion1)?,
        ids: [0; JOBS.len()],
        scripts,
        busy: Cell::new(false),
        completed: Cell::new(None),
    });
    for i in 0..JOBS.len() {
        check(app.commands.AEGP_GetUniqueCommand.ok_or(ERR)?(
            &mut app.ids[i],
        ))?;
    }
    let add = app.commands.AEGP_InsertMenuCommand.ok_or(ERR)?;
    let remove = app.commands.AEGP_RemoveMenuCommand.ok_or(ERR)?;
    let cmd = reg.AEGP_RegisterCommandHook.ok_or(ERR)?;
    let update = reg.AEGP_RegisterUpdateMenuHook.ok_or(ERR)?;
    let finish = reg.AEGP_RegisterDeathHook.ok_or(ERR)?;
    let mut inserted = 0;
    let insert = (|| {
        for (i, (name, _)) in JOBS.iter().enumerate() {
            let label = CString::new(*name).map_err(|_| ERR)?;
            check(add(
                app.ids[i],
                label.as_ptr(),
                AEGP_Menu_EXPORT as _,
                AEGP_MENU_INSERT_AT_BOTTOM,
            ))?;
            inserted += 1;
        }
        // One hook dispatches all our command IDs. Leave every other command alone.
        check(cmd(
            id,
            AEGP_HP_BeforeAE,
            AEGP_Command_ALL as _,
            Some(command),
            ptr::null_mut(),
        ))?;
        check(update(id, Some(menu), ptr::null_mut()))?;
        check(finish(id, Some(death), ptr::null_mut()))
    })();
    if let Err(e) = insert {
        for i in 0..inserted {
            remove(app.ids[i]);
        }
        return Err(e);
    }
    if std::env::var_os("BLOOD_PLUGIN_TRACE").is_some() {
        eprintln!("Blood commands {:?}", app.ids);
    }
    *global = Box::into_raw(app).cast();
    Ok(())
}

/// # Safety
/// Called by After Effects on its main thread with the AEGP initialization ABI.
#[no_mangle]
pub unsafe extern "C" fn EntryPointFunc(
    basic: *mut SPBasicSuite,
    _: i32,
    _: i32,
    id: AEGP_PluginID,
    global: *mut AEGP_GlobalRefcon,
) -> A_Err {
    let rc = guard(|| setup(basic, id, global));
    if std::env::var_os("BLOOD_PLUGIN_TRACE").is_some() {
        eprintln!("Blood init {id}, result {rc}");
    }
    rc
}
const _: AEGP_PluginInitFunc = Some(EntryPointFunc);
