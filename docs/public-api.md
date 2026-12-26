# Public API

External plugins use the C ABI declared in `include/CKAngelScript.h`. The ABI is an opaque `CKAngelScript *` plus `CKAngelScript...` functions. It does not expose the internal `ScriptManager` C++ class or a virtual C++ interface.

For C++ callers, the same header provides `CKAngelScriptApi`, a small non-owning wrapper over the C functions, plus move-only RAII wrappers for object/function/method/execution handles.

## Upgrading to 0.7.0

This SDK targets AngelScript 2.39.0. API 9 retains the API 8 exports, structure
prefixes and calling conventions. Existing DEFAULT modules keep their ordinary
scheduler and engine access. Hosts that required exactly API 8 must update
their version check and rebuild. The runtime reports its real version.

1. Read `CKAngelScriptGetApiVersion()` before borrowing engine interfaces.
   The common SDK accepts `CKAS_MIN_COMPATIBLE_API_VERSION` through
   `CKAS_API_VERSION` (8–9). Managed hosts require version 9.
2. Resolve the symbols your host uses and check each required feature with
   `CKAngelScriptHasFeature`. A symbol or feature that is absent makes the
   corresponding service unavailable. A managed host must not silently load
   a script as DEFAULT.
3. Use both headers from the same package. Select the archive that matches
   the runtime, platform and architecture in `share/CKAngelScript/CKAngelScript.runtime.json`.

| API 9 capability | New exports |
| --- | --- |
| `CKAS_FEATURE_MANAGED_FILES` | `CKAngelScriptLoadManagedModule` |
| `CKAS_FEATURE_MANAGED_INCLUDES` | `CKAngelScriptLoadMappedManagedModule` |
| `CKAS_FEATURE_MANAGED_INITIALIZATION` | `CKAngelScriptInitializeManagedModule` |
| `CKAS_FEATURE_MANAGED_ASYNC` | `CKAngelScriptConfigureManagedAsync`, `CKAngelScriptBindAsyncOwner`, `CKAngelScriptGateAsyncOwner`, `CKAngelScriptReadAsyncOwner`, `CKAngelScriptAsyncOwnerDiagnostic`, `CKAngelScriptStopAsyncOwner`, `CKAngelScriptDrainAsyncOwner` |
| Borrowed dictionary iteration (check the symbol directly) | `CKAngelScriptVisitDictionary` |

## API 9 managed snapshots

Check API version 9, the managed files, initialization and includes features,
and the corresponding symbols before using this opt-in workflow. Ordinary
API 8 modules keep their existing include and global initialization behavior.

1. Load an in-memory module with `CKAngelScriptLoadManagedModule` for exact
   section names or `CKAngelScriptLoadMappedManagedModule` for an authoritative
   host mapping. The latter borrows the table only for the load. Keys are raw
   UTF-8 include spellings, relative to the host's common source root. Values
   are exact snapshot section names. The host validates paths and chooses the
   Unicode normalization. Unmapped spellings never fall back to disk.
2. Reflect the compiled module and verify its declarations. Discard a rejected
   generation with the normal unload operation. Imported functions fail the
   build before global initialization.
3. Pass the module name and its generation to
   `CKAngelScriptInitializeManagedModule` before constructing objects or calling
   script code. Initialization can be attempted once. Unload on failure.
   Serialize module mutation on the host thread as for other builds.

## Upgrading to 0.6.0

CKAngelScript API 8 requires AngelScript 2.39.0. Rebuild native extensions with
both headers from the same SDK. AngelScript changed the signatures of
`RegisterEnum`, `RegisterEnumValue` and `GetEnumValueByIndex`, and the layout
of C++ interfaces such as `asITypeInfo`. The soft loader rejects API 7.
For new consumers, follow the API 9 negotiation procedure above before
registering extensions or borrowing any engine interfaces.

The typed helpers `CKAngelScriptArgSetInt` and `CKAngelScriptResultGetInt`
accept `int` and 32-bit enums passed by value. Other enum widths and references
return `CKAS_TYPEMISMATCH`. On a read mismatch the output is zero.

## Getting CKAngelScript

```cpp
#include "CKAngelScript.h"

CKAngelScript *angelScript = CKGetAngelScript(context);
if (!angelScript) {
    return;
}
```

With the C++ wrapper:

```cpp
CKAngelScriptApi api = CKAngelScriptApi::Get(context);
if (!api.IsValid()) {
    return;
}
```

The handle is owned by CKAngelScript. Do not allocate, delete, or cast it to CKAngelScript internals.

Use `CKAngelScriptGetApiVersion()` and `CKAngelScriptHasFeature()` before consuming optional ABI surfaces from a soft loader. `CKAS_FEATURE` describes the binary API surface only; it does not mean the script engine is initialized or a module is loaded. Feature names are exact: module lifecycle, raw AngelScript access, function handles/execution/resume, object handles, object type namespace lookup, synchronous object method calls, typed arg/result helpers, stack traces, engine extensions, public struct initializers, status text, metadata reflection, script array access, active-context host exceptions, source-section loading, object handle argument writing, module imports, module bytecode, module replacement transactions, module graph diagnostics, module fingerprints, and garbage collection suppression.

## Optional Plugin Integration

Virtools plugins that should keep working without `AngelScript.dll` should soft-load the extension API instead of linking directly to the DLL. `CKAngelScriptExtensionApi` is a small header-only function table for that path:

```cpp
#include <windows.h>
#include "CKAngelScript.h"

static CKAngelScriptRawProc ResolveCkasSymbol(void *module, const char *name) {
    return reinterpret_cast<CKAngelScriptRawProc>(
        GetProcAddress(static_cast<HMODULE>(module), name));
}

HMODULE module = GetModuleHandleA("AngelScript.dll");
CKAngelScriptExtensionApi ckas;
if (!module || !CKAngelScriptLoadExtensionApi(&ckas, ResolveCkasSymbol, module)) {
    return; // CKAngelScript is optional for this plugin.
}

CKAngelScriptResult result;
CKAS_STATUS status =
    CKAngelScriptRegisterEngineExtensionWithApi(
        &ckas,
        context,
        "BML",
        RegisterBmlApi,
        bridge,
        CKAS_ENGINEEXTENSION_DEFAULT,
        &result);
```

Call `CKAngelScriptUnregisterEngineExtensionWithApi(&ckas, context, "BML", &result)` before the owning plugin state is destroyed. The v6 helper table also resolves module import, bytecode, module graph, and fingerprint entry points for optional integrations that need script-library mechanics without taking a hard DLL link dependency.

Extension registration failures are returned through `CKAngelScriptResult` and normally also written to the CKAngelScript console and log. Use `CKAS_ENGINEEXTENSION_NO_DIAGNOSTIC_OUTPUT` only when the caller deliberately probes a failure path and consumes the returned diagnostic itself; genuine unexpected failures should remain visible.

## Handle Model

The public API deliberately separates borrowed AngelScript pointers from CKAngelScript handles:

- `CKAngelScriptBorrowEngine`, `CKAngelScriptBorrowActiveContext`, `CKAngelScriptBorrowModule`, and `CKAngelScriptBorrowFunctionBy*` return borrowed `asIScript*` pointers through out parameters. CKAngelScript does not `AddRef` them. Callers must not release them.

- `CKAngelScriptFunction` and `CKAngelScriptMethod` are symbol handles. They store owner, module/class identity, lookup key, and module generation. They do not retain `asIScriptFunction *` and do not block unload.
- `CKAngelScriptObject` owns a live `asIScriptObject`. It blocks unload/replace of its module until released.
- `CKAngelScriptExecution` owns runtime execution state. It blocks unload/replace of its module until released.

Borrowed raw AngelScript pointers are escape hatches. Directly mutating module import bindings through `asIScriptModule` bypasses CKAngelScript's import dependency tracking, so provider reload blocking and reload diagnostics only cover bindings made through `CKAngelScriptBindImportedFunction()` or `CKAngelScriptBindAllImportedFunctions()`.

The public ABI enforces CKAngelScript's own engine, module, handle, execution, and reentrancy invariants. It does not define an embedder-specific phase allowlist for script-visible CK/Vx calls; hosts such as mod loaders must define their reload transaction and external-side-effect boundary above this API.

All out pointer APIs clear the out pointer before validation and leave it null on failure.

All public options and engine-extension structs must be zero-initialized and set `Size >= sizeof(the matching header struct)`. `Size == 0` or a truncated struct returns `CKAS_INVALIDARGUMENT`; larger sizes are accepted so future struct extensions can be ignored by older binaries.

## Garbage collection during module preflight

Check `CKAS_FEATURE_GC_SUPPRESSION` and resolve
`CKAngelScriptBeginGarbageCollectionSuppression` and
`CKAngelScriptEndGarbageCollectionSuppression` when loading CKAngelScript
dynamically. Pair calls on the owning engine thread outside script execution.
Scopes nest on the same engine and leave other engines independent. End of the
outermost scope restores the previous automatic GC setting without running GC.

This scope suppresses AngelScript automatic GC and CKAngelScript's own full
and incremental collection passes, including the temporary module cleanup in
source and bytecode load, import rebinding, and module unload. Use it for
private, uninitialized modules. Defer global initialization separately while
compiling and avoid replacement or unload of live modules during preflight.
Immediate reference-count releases and destruction of initialized module
globals still follow AngelScript semantics. Finish the scope before script
execution or engine shutdown, and leave direct GC and automatic GC property
changes outside the scope.

## Callback User Data Lifetime

CKAngelScript never owns callback `UserData`. The caller is always responsible for storage lifetime, but each API retains it for a different duration:

| Callback path | Lifetime contract |
| --- | --- |
| `CKAngelScriptEnumerateMetadata` | `userData`, `CKAngelScriptMetadataEntry`, and metadata strings are borrowed only for the current enumeration callback. Copy anything that must survive the callback. Module mutation from the callback returns `CKAS_INVALIDSTATE`. |
| `CKAngelScriptEnumerateImportedFunctions` | `userData`, `CKAngelScriptImportEntry`, and import strings are borrowed only for the current enumeration callback. Copy anything that must survive the callback. Module mutation from the callback returns `CKAS_INVALIDSTATE`. |
| `CKAngelScriptEnumerateBoundImportEdges` / `CKAngelScriptEnumerateModuleIncludeEdges` | `userData`, edge structs, and edge strings are borrowed only for the current enumeration callback. Copy anything that must survive the callback. Module mutation from the callback returns `CKAS_INVALIDSTATE`. |
| `CKAngelScriptSaveModuleBytecode` / `CKAngelScriptLoadModuleBytecode` | `Write`, `Read`, and `UserData` are borrowed only until the bytecode call returns. Module mutation from these callbacks returns `CKAS_INVALIDSTATE`; recursive bytecode save/load from bytecode callbacks is also rejected. |
| `CKAngelScriptCallObjectMethod` | `WriteArgs`, `ReadResult`, and `UserData` are borrowed only until the synchronous call returns. Do not store `CKAngelScriptArgWriter` or `CKAngelScriptResultReader` pointers. Module mutation from these callbacks returns `CKAS_INVALIDSTATE`. |
| `CKAngelScriptStartExecution` / `CKAngelScriptResumeExecution` | `ConfigureContext`, `ReadResult`, and `UserData` from `CKAngelScriptExecutionStepOptions` are borrowed only for that one start/resume call. Suspend does not retain them; pass fresh step options when resuming. Module mutation from these callbacks returns `CKAS_INVALIDSTATE`. |
| `CKAngelScriptRegisterEngineExtension` | `Register` and `UserData` are retained until `CKAngelScriptUnregisterEngineExtension` succeeds or the CKAngelScript manager is destroyed. If immediate registration fails, they are not retained. |

`CKAngelScriptFunctionExecutionOptions::BehaviorContext` is the exception: CKAngelScript copies it into the execution handle during `CreateFunctionExecution`, so the source pointer only needs to survive that call.

All option struct strings are call-scope. `LoadOptions`, `FunctionOptions`, `ObjectOptions`, and `MethodOptions` borrow caller strings only for the API call; public handles copy the identity they need to survive unload/reload checks.

## Initialization And Diagnostics

Use the initializer helpers instead of writing `Size` by hand:

```c
CKAngelScriptResult result;
CKAngelScriptInitResult(&result);

CKAngelScriptFunctionOptions find;
CKAngelScriptInitFunctionOptions(&find);
find.ModuleName = "example_api";
find.FunctionDecl = "int add_five(int)";

CKAngelScriptFunction *function = NULL;
CKAS_STATUS status = CKAngelScriptFindFunction(angelScript, &find, &function, &result);
if (status != CKAS_OK) {
    const char *name = CKAngelScriptGetStatusName(status);
    const char *description = CKAngelScriptGetStatusDescription(status);
}
```

Initializer helpers are null-safe no-ops. Status text helpers return static strings, never allocate, and do not update `CKAngelScriptGetLastResult()`.

## Module Lifecycle

```cpp
CKAngelScriptResult result;
CKAngelScriptInitResult(&result);
CKAS_STATUS status =
    CKAngelScriptCompileModule(angelScript,
                              "example_api",
                              "int add_five(int value) { return value + 5; }",
                              CKAS_COMPILE_REPLACEEXISTING,
                              &result);
```

`CKAngelScriptLoadOptions` accepts exactly one source: `Filename`, `Filenames` plus `FileCount`, `Code`, or `Sections` plus `SectionCount`. File paths passed to this API are UTF-8. `Code` is an explicit in-memory source even when it is an empty string. `Sections[0]` is the entry section; the remaining sections are an in-memory include snapshot used by `#include` resolution and are not automatically compiled unless included. Snapshot section names must be unique after the same path normalization used for include resolution. Unknown flags return `CKAS_INVALIDARGUMENT`. Replacing an existing module requires `CKAS_LOAD_REPLACEEXISTING` or `CKAS_COMPILE_REPLACEEXISTING`; without replace, duplicates return `CKAS_ALREADYEXISTS`.

Module replacement is atomic at the public API boundary: if the replacement source fails to compile or load, the old module remains available and its generation is unchanged. Successful replacement bumps the generation once.

`CKAngelScriptGetModuleGeneration()` returns the generation tracked by CKAngelScript. Symbol handles created before an unload/replace later fail with `CKAS_STALEHANDLE`.

## Module Imports And Bytecode

CKAngelScript exposes AngelScript function imports as explicit host-controlled bindings. Use `CKAngelScriptGetImportedFunctionCount()` or `CKAngelScriptEnumerateImportedFunctions()` to inspect a module's imports. `CKAngelScriptBindImportedFunction()` binds one import by index; if `SourceModuleName` or `FunctionDecl` is omitted, CKAngelScript uses the source module and declaration written in the script import. If a single rebind fails after CKAngelScript already tracked a previous binding for that import, CKAngelScript restores that previous binding before returning. `CKAngelScriptBindAllImportedFunctions()` first resolves every import, then commits the bindings; missing source modules or functions return `CKAS_NOTFOUND` without changing the importing module. Incompatible bindings return `CKAS_TYPEMISMATCH`.

```angelscript
import int add_score(int value) from "score_lib";
```

```cpp
CKAngelScriptImportBindOptions bind = CKAngelScriptApi::ImportBindOptions("consumer", 0);
CKAS_STATUS status = CKAngelScriptBindImportedFunction(angelScript, &bind, &result);
```

`CKAngelScriptUnbindImportedFunction()` and `CKAngelScriptUnbindAllImportedFunctions()` remove bindings from the importing module. Bind and unbind operations change the importing module generation, so old consumer symbol/execution handles become stale. Bindings point at the provider function resolved at bind time; replacing or unloading a provider module with CKAngelScript-tracked bound consumers returns `CKAS_INUSE`. Reload coordinators should replace or unbind affected consumers before replacing the provider, then rebind consumers after provider generation changes.

`CKAngelScriptEnumerateBoundImportEdges()` reports only CKAngelScript-tracked import bindings, i.e. bindings made through `CKAngelScriptBindImportedFunction()` or `CKAngelScriptBindAllImportedFunctions()`. Raw `asIScriptModule::BindImportedFunction()` calls remain possible through borrowed modules, but they do not enter the CKAngelScript graph and do not participate in provider reload blocking.

`CKAngelScriptEnumerateModuleIncludeEdges()` reports source-section snapshot includes that CKAngelScript resolved through its in-memory include callback. It is an explanation graph for diagnostics and reload planning; it does not replace AngelScript/`CScriptBuilder` include resolution, and manifest/catalog policy must not be treated as the source of truth. File-backed includes resolved internally by `CScriptBuilder` are not synthesized into this graph. Bytecode-only modules have no include edge side data unless the host supplies its own sidecar.

Bytecode APIs use caller-provided read/write callbacks, so CKAngelScript never allocates byte buffers that the caller must free:

```cpp
CKAngelScriptBytecodeSaveOptions save =
    CKAngelScriptApi::BytecodeSaveOptions("score_lib", WriteBytes, userData);
CKAS_STATUS status = CKAngelScriptSaveModuleBytecode(angelScript, &save, &result);
```

`CKAngelScriptSaveModuleBytecode()` is a read-only module operation and may be called from non-bytecode CKAngelScript callbacks, for example metadata enumeration. The bytecode `Write`/`Read` callbacks themselves are not reentrant: calling bytecode save/load again from those callbacks returns `CKAS_INVALIDSTATE`.

`CKAngelScriptLoadModuleBytecode()` creates a module from bytecode. Loading over an existing module requires `CKAS_BYTECODE_REPLACEEXISTING`; without it, duplicates return `CKAS_ALREADYEXISTS`. Live `CKAngelScriptObject` or `CKAngelScriptExecution` handles block bytecode replacement with `CKAS_INUSE`. Replacement is transactional at the public API boundary: CKAngelScript first loads the bytecode into a transient module, snapshots it, then commits it under the requested module name. Failed loads or failed commits leave the previous module and generation unchanged when rollback succeeds. Successful bytecode replacement bumps module generation and stale-checks old symbol handles.

Bytecode stores AngelScript module code, not CKAngelScript's `CScriptBuilder` side data. Modules loaded only from bytecode can execute and expose normal AngelScript functions/imports, but `CKAngelScriptEnumerateMetadata()` has no source metadata to report unless the host keeps a separate source/metadata sidecar and loads from source when metadata is needed.

`CKAngelScriptGetModuleFingerprint()` returns a lightweight diagnostic summary for an active module: CKAS API version, AngelScript version/options, module kind, generation, source snapshot hash, include edge hash, declared import hash, bound import hash, and a combined FNV-1a 64-bit hash. It is meant for cache diagnostics and hot-reload decisions, not as a security boundary. The source hash is based on CKAngelScript's cached source sections; file-backed modules whose code is not retained only hash their section identities.

AngelScript bytecode is not a stable interchange format. A persistent cache key must include at least the CKAngelScript API version, AngelScript version, engine options, build flags, and a hash of the registered host API surface. The module fingerprint can contribute diagnostics to that key, but it is not a replacement for a real host registration surface hash. Do not reuse bytecode across CKAngelScript or registration changes unless the cache key proves compatibility.

## Function Lookup And Execution

Create a symbol handle, then create execution handles from it:

```cpp
CKAngelScriptFunctionOptions find;
CKAngelScriptInitFunctionOptions(&find);
find.ModuleName = "example_api";
find.FunctionDecl = "int add_five(int)";

CKAngelScriptFunction *function = nullptr;
CKAS_STATUS status = CKAngelScriptFindFunction(angelScript, &find, &function, &result);
```

`FunctionName` and `FunctionDecl` are exactly-one options. Name lookup returns `CKAS_AMBIGUOUS` when multiple overloads match. `FunctionDecl` lookup is preferred for overloads.

The C++ wrapper keeps the same status-returning model but removes the manual release path for common use:

```cpp
CKAngelScriptResult result = CKAngelScriptApi::Result();
CKAngelScriptFunctionHandle function;
CKAS_STATUS status =
    api.FindFunctionByDecl("example_api", "int add_five(int)", function, &result);
if (!function) {
    const char *name = CKAngelScriptApi::StatusName(status);
}
```

Move-only handle wrappers expose `Reset()` for explicit release or replacement. `Reset()` returns a `CKAS_STATUS`; when release fails, for example because the handle is active in a callback, the wrapper keeps the old handle so ownership is not silently lost.

```cpp
struct AddData {
    int Input = 0;
    int Output = 0;
};

CKAS_STATUS ConfigureAdd(asIScriptContext *ctx, void *userData) {
    auto *data = static_cast<AddData *>(userData);
    return ctx->SetArgDWord(0, static_cast<asDWORD>(data->Input)) >= 0
        ? CKAS_OK
        : CKAS_EXECUTIONFAILED;
}

CKAS_STATUS ReadAddResult(asIScriptContext *ctx, void *userData) {
    auto *data = static_cast<AddData *>(userData);
    data->Output = static_cast<int>(ctx->GetReturnDWord());
    return CKAS_OK;
}

AddData data;
data.Input = 37;

CKAngelScriptFunctionExecutionOptions exec =
    CKAngelScriptApi::FunctionExecutionOptions(function);
CKAngelScriptExecutionStepOptions step =
    CKAngelScriptApi::ExecutionStepOptions(ConfigureAdd, ReadAddResult, &data);

CKAngelScriptExecution *execution = nullptr;
status = CKAngelScriptCreateFunctionExecution(angelScript, &exec, &execution, &result);
if (status == CKAS_OK) {
    status = CKAngelScriptStartExecution(angelScript, execution, &step, &result);
    CKAngelScriptReleaseExecution(angelScript, execution, &result);
}
CKAngelScriptReleaseFunction(angelScript, function, &result);
```

`StartExecution` only accepts `CKAS_EXECUTION_READY`. `ResumeExecution` only accepts `CKAS_EXECUTION_SUSPENDED`. Invalid transitions return `CKAS_INVALIDSTATE` and leave the stored execution result unchanged. On resume, `ConfigureContext` is an optional raw context hook called before the suspended context continues; it must not rewrite initial arguments that have already been consumed. `ReadResult` is called only when the script reaches a finished state, not when it suspends. `CancelExecution` accepts ready, running, or suspended executions, returns `CKAS_OK` when accepted, and stores `CKAS_CANCELLED` in the execution result. CK Reset, End, and object clear also cancel running or suspended public executions; the stored cancellation reason identifies the host transition, and a later resume is rejected. Cancelling a finished, failed, or already cancelled execution returns `CKAS_INVALIDSTATE` and leaves the stored execution result unchanged. If `CKAS_CALL_NO_SUSPEND` is set and a script suspends, CKAngelScript aborts the context and returns `CKAS_UNSUPPORTED`.

## Object And Method Calls

Object/method APIs are for synchronous class method calls without exposing `asIScriptObject`, `asIScriptFunction`, or `asIScriptContext` directly:

```cpp
CKAngelScriptObjectOptions objectOptions =
    CKAngelScriptApi::ObjectOptions("example_api", "ExampleMod");

CKAngelScriptObject *object = nullptr;
CKAngelScriptCreateObject(angelScript, &objectOptions, &object, &result);

CKAngelScriptMethodOptions methodOptions =
    CKAngelScriptApi::MethodByDeclOptions(object, "int Add(int)");

CKAngelScriptMethod *method = nullptr;
CKAngelScriptFindObjectMethod(angelScript, &methodOptions, &method, &result);
```

For namespaced types, use `ObjectOptionsByNamespace("module", "MyNamespace", "ExampleMod")`
or `ObjectOptionsByDecl("module", "MyNamespace::ExampleMod")`. `ClassNamespace`
cannot be combined with `TypeDecl`. Soft loaders that set `ClassNamespace` must require
`CKAS_FEATURE_OBJECT_TYPE_NAMESPACE`; older CKAngelScript builds may accept the smaller
v3 object options struct but ignore the namespace field.

This is the baseline object identity model. CKAngelScript does not expose
create-by-metadata-entry or create-by-AngelScript-type-id APIs; metadata
reflection is for discovery and diagnostics, while object creation uses
`ModuleName + ClassName + optional ClassNamespace` or `ModuleName + TypeDecl`.
Object method lookup stays scoped to a live `CKAngelScriptObject` handle, so
method handles inherit the object's module, type namespace, and generation.

`MethodName` and `MethodDecl` are exactly-one options. Missing symbols return `CKAS_NOTFOUND`; overloaded name lookup returns `CKAS_AMBIGUOUS`.

Arguments and return values are written through callbacks:

```cpp
struct CallData {
    int Input = 0;
    int Output = 0;
};

CKAS_STATUS WriteAddArgs(CKAngelScriptArgWriter *writer, void *userData) {
    auto *data = static_cast<CallData *>(userData);
    return CKAngelScriptArgSetInt(writer, 0, data->Input);
}

CKAS_STATUS ReadAddResult(CKAngelScriptResultReader *reader, void *userData) {
    auto *data = static_cast<CallData *>(userData);
    return CKAngelScriptResultGetInt(reader, &data->Output);
}

CKAngelScriptObjectMethodExecuteOptions call =
    CKAngelScriptApi::ObjectMethodExecuteOptions(
        object,
        method,
        WriteAddArgs,
        ReadAddResult,
        &data,
        CKAS_CALL_NO_SUSPEND);

CKAS_STATUS status = CKAngelScriptCallObjectMethod(angelScript, &call, &result);
```

Use `CKAngelScriptArgSetBorrowedObject` only for borrowed object reference
parameters such as `const T &in`. Use `CKAngelScriptArgSetObjectHandle` for
handle parameters such as `T@`; it accepts null handles and relies on
AngelScript's normal handle AddRef/Release behavior for the duration of the
call. For script class or interface handle parameters, pass a
`CKAngelScriptObject *` created by CKAngelScript. For application-registered
reference types, pass the raw host object pointer registered with AngelScript.

Typed helpers support `bool`, `int`, `float`, `string`, and explicitly borrowed host objects. Borrowed object arguments are for callback-local views already registered with the engine and must target read-only input references.

Release handles when the host no longer needs them:

```cpp
CKAngelScriptReleaseMethod(angelScript, method, &result);
CKAngelScriptReleaseObject(angelScript, object, &result);
```

`CKAngelScriptCreateObjectMethodExecution` is intentionally not exported. Object-method resume is not part of the public ABI until it is implemented honestly.

## Raw Borrowing

Raw access is available for plugins that intentionally want AngelScript primitives:

```cpp
asIScriptModule *module = nullptr;
CKAS_STATUS status =
    CKAngelScriptBorrowModule(angelScript, "example_api", &module, &result);
```

Borrowed pointers are only valid under normal AngelScript/module lifetime rules. CKAngelScript does not extend their lifetime. Raw modules created directly on the borrowed engine are visible to `CKAngelScriptHasModule()`, `CKAngelScriptBorrowModule()`, replacement APIs, and `CKAngelScriptUnloadModule()`, but CKAngelScript only tracks import dependency and include explanation edges created through its public load/import APIs. Raw module mutation can make CKAngelScript graph and fingerprint data advisory until the module is reloaded through CKAngelScript. `BorrowActiveContext` only returns a context whose engine belongs to the same CKAngelScript manager; otherwise it returns `CKAS_NOTFOUND`.

## Metadata Reflection

CKAngelScript preserves AngelScript `CScriptBuilder` metadata for source-compiled modules and source-loaded modules, then exposes it through enumeration:

```cpp
CKAS_STATUS OnMetadata(const CKAngelScriptMetadataEntry *entry,
                       CKDWORD index,
                       const char *metadata,
                       void *userData) {
    // Copy data you need to keep after this callback returns.
    return CKAS_OK;
}

CKAS_STATUS status =
    CKAngelScriptEnumerateMetadata(angelScript, "example_api", OnMetadata, userData, &result);
```

`CKAngelScriptMetadataEntry::Target` identifies whether the metadata belongs to a type, type method, global function, global variable, or type property. `Name`, `Namespace`, `Declaration`, `ParentTypeName`, and `ParentTypeNamespace` are borrowed strings valid only for the callback duration. Returning any status other than `CKAS_OK` stops enumeration and becomes the API return status.

This API is intentionally a reflection primitive. CKAngelScript does not define host-specific script mod manifests, namespace rules, or discovery policy; applications such as BML should consume standard AngelScript metadata and apply their own policy above this boundary.

## Engine Extensions

Host plugins can register additional AngelScript APIs without adding host-specific code to CKAngelScript itself:

```cpp
CKAngelScriptEngineExtension extension;
CKAngelScriptInitEngineExtension(&extension);
extension.Name = "BML";
extension.Register = RegisterBmlApi;
extension.UserData = bridge;

CKAngelScriptRegisterEngineExtension(angelScript, &extension, &result);
```

CKAngelScript copies the extension name internally and retains the callback for future engine rebuilds. Duplicate names return `CKAS_ALREADYEXISTS`. Successful extension registration is wrapped in an AngelScript config group named from the extension; callbacks must not call `BeginConfigGroup` or `EndConfigGroup`. `CKAngelScriptUnregisterEngineExtension(angelScript, name, result)` removes that config group from the current engine and deletes the retained callback. If loaded modules or live script objects still reference the extension surface, unregister returns `CKAS_INUSE` and keeps the retained callback.

Callbacks return `>= 0` on success and `< 0` on failure. If `errorMessage` is set, CKAngelScript copies it into registration diagnostics. A failing immediate callback returns `CKAS_EXECUTIONFAILED`, rolls back its config group, and is not retained.

## Result Lifetime

`CKAngelScriptResult::ErrorMessage` and `StackTrace` are borrowed strings.

- Output-parameter results and `CKAngelScriptGetLastResult()` remain valid until the next CKAngelScript API call that updates the last result.
- `CKAngelScriptBorrowExecutionResult()` strings remain valid until the execution handle is released or started/resumed/cancelled again.
- If a status-returning C entry point is called with an invalid `CKAngelScript *`, the output result is filled from static diagnostics when a result pointer is supplied; no manager exists, so `CKAngelScriptGetLastResult()` is not updated.

Copy strings if they must outlive those boundaries.

Typed result helpers clear their writable out parameters before validation. `CKAngelScriptResultGetString()` reports the required size for `CKAS_BUFFERTOOSMALL`, but clears the buffer before copying.

`CKAngelScriptGetStatusName()` and `CKAngelScriptGetStatusDescription()` return static text for every `CKAS_STATUS`; unknown numeric values return stable fallback strings.

## Unload Constraints

`CKAngelScriptObject` and `CKAngelScriptExecution` handles block unload/replace of their module and cause `CKAS_INUSE`. Live AngelScript Component and Executor states are internal consumers and enforce the same rejection policy. Release or retire those consumers before unloading or replacing a module.

`CKAngelScriptFunction` and `CKAngelScriptMethod` symbol handles do not block unload. They become stale across unload/replace and later use returns `CKAS_STALEHANDLE`.

## Status Values

| Status | Meaning |
| --- | --- |
| `CKAS_OK` | Operation succeeded. |
| `CKAS_INVALIDARGUMENT` | Bad options, unknown flags, null out pointer, or missing required fields. |
| `CKAS_NOTINITIALIZED` | CKAngelScript or the engine is not ready. |
| `CKAS_NOTFOUND` | Module or symbol was not found. |
| `CKAS_COMPILEERROR` | Module compilation failed. |
| `CKAS_EXECUTIONFAILED` | Runtime execution failed. |
| `CKAS_SUSPENDED` | Execution awaits async work. |
| `CKAS_CANCELLED` | Execution result was cancelled. |
| `CKAS_STALEHANDLE` | Symbol/execution handle belongs to an old module generation. |
| `CKAS_UNSUPPORTED` | Requested mode is not implemented, such as no-suspend on a suspending script. |
| `CKAS_TYPEMISMATCH` | Argument writer or result reader type does not match the target declaration. |
| `CKAS_BUFFERTOOSMALL` | String result buffer is too small; inspect required size. |
| `CKAS_INVALIDSTATE` | The handle state does not allow this transition. |
| `CKAS_INUSE` | Module unload/replace or extension unregister is blocked by live references. |
| `CKAS_ALREADYEXISTS` | Module or extension already exists. |
| `CKAS_AMBIGUOUS` | Name lookup matched multiple overloads. |
| `CKAS_FOREIGNHANDLE` | Handle belongs to another CKAngelScript manager. |

### Managed asynchronous work (API 9)

Check `CKAS_FEATURE_MANAGED_ASYNC` and resolve all seven async exports. On the
engine thread, call `CKAngelScriptBindAsyncOwner` once for the initialized
module generation at activation. Treat its output as an opaque capability.
Calls from that module and tasks spawned by it inherit this owner.
Synchronous managed calls cannot await a task, including a completed task.

New owners start closed. Before dispatch, use `CKAngelScriptGateAsyncOwner` with the same nonzero
quota group for all generations of a Mod. A disabled owner cannot schedule
or resume work. Gating fails while the owner is executing. The group cannot
be changed after assignment. Copy the latest borrowed diagnostic from
`CKAngelScriptAsyncOwnerDiagnostic` before another scheduler operation.
Close admission with `CKAngelScriptStopAsyncOwner`, then call
`CKAngelScriptDrainAsyncOwner` outside script execution at a safe point.
Drain cancels tracked work and invalidates the capability. If called while
script code is executing, retry at the next safe point. Unload the module
only after successful drain. The same rule applies to source, compile and bytecode replacement. A module discarded before binding needs no drain.

### Managed scheduler limits (API 9)

Call `CKAngelScriptConfigureManagedAsync` on the engine thread with positive
global and per-owner outstanding limits and finite positive millisecond budgets.
The scheduler rotates owners and tasks between frames. A long resume finishes
cooperatively. `CKAngelScriptReadAsyncOwner` returns the cumulative slow-resume
count and a sticky failure bit until drain. Mark a pending managed task with
`task.FailOwner()` to opt into failure propagation. Cancellation never sets the bit.
A managed aggregate observes its children. Cancelling it leaves them running.
The ordinary scheduler retains its original policies.

API 9 exposes CKAngelScriptVisitDictionary for synchronous read-only iteration over a borrowed script dictionary. The callback receives key bytes, AngelScript type ID and the add-on value address. Copy values during the callback. Do not mutate the dictionary during enumeration. A non-OK result ends enumeration immediately.
