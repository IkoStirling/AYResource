# Cross-module load / own / unload contracts (P6)

This is the binding contract for L2 (AYResource) vs L3 (AYRenderer) ownership.
See also [`runtime-conventions.md`](runtime-conventions.md) and [`pipeline-roadmap.md`](pipeline-roadmap.md).

## 1. Who holds what

| Layer | Type | Owner | Lifetime |
|-------|------|-------|----------|
| L2 CPU asset | `shared_ptr<IResource>` / `IMesh`… | `ResourceCache` (strong / grace / weak) + live `ResourceHandle<T>` pins | Until `unload*` / LRU demote + grace expiry, or last external `shared_ptr` drops |
| L2 accessor | `ResourceHandle<T>` | Caller (game / editor) | Registers path on cache; `get()` re-reads cache after hot-reload |
| L2 transient | `shared_ptr<T>` from `load<T>` | Caller | Keeps object alive even after cache remove until released |
| L3 GPU | `MeshHandle` / `MaterialHandle` / `TextureHandle` | `RenderResourceManager` maps | Until `destroy*` / `shutdown`, or path re-upload on hot-reload (**stable id**) |

**Rule:** L3 upload copies CPU data into GPU buffers. Renderer does **not** retain L2 `shared_ptr` after `loadMesh` / `loadMaterial` / `loadTexture` returns.

```
Game / ECS
  → ResourceManager::load<IMesh>(path)          // L2
  → Renderer::loadMesh(path)                    // L2 load + L3 upload; keep MeshHandle
  → draw with MeshHandle                        // never hold raw IMesh* across frames as ownership
```

## 2. Unload / trim vs hot-reload

| API | L2 effect | Notifies L3? | Notes |
|-----|-----------|--------------|-------|
| `unloadResource` / `unloadAll` / `unloadTagged*` | Remove from cache (strong/grace/weak for path) | **No** | Intentional: GPU may still draw last upload |
| `trimCache` | LRU demote under budget | **No** | May resurrect via weak/grace |
| File change → `_handleHotReload` | `unload` + eager `_loadInternal` + `setOnHotReload` | **Yes** (via callback) | Renderer installs `onResourceFileChanged` |
| `reloadResource` | In-place `IResource::reload` if cached | **No** | Prefer hot-reload path for disk edits |

**Cross-module notify convention:** the only automatic L2→L3 sync is **hot-reload**:

```
HotReloadWatcher → ResourceManager::_handleHotReload
  → setOnHotReload(path)
       → RenderResourceManager::onResourceFileChanged(path)  // stable handle ids
```

Frame pump: `Renderer::pollResourceHotReload()` → `ResourceManager::update`.

Async loads register automatic watches from scheduler workers. The watch list,
polling and debounce state are synchronized. The owner thread dispatches each
callback outside the watcher lock, so the callback can modify watches.
ResourceManager cancels and waits for its existing loads before destroying the
watcher and load state. Load requests made by draining callbacks resolve to
null immediately.
An async request can hand a cached placeholder to the caller and report the
failed load event. A successful completion reports a loaded asset.

A synchronous load joins an in-progress dependency. Its own load state stays
Loading until dependencies return an asset or a fallback. A dependency edge
that would form a wait cycle is skipped.

Each value copy of a ResourceHandle owns its own cache pin. Cache clear and
rebuild discard residency and retain pins owned by surviving handles. Strong
byte accounting charges the resource size when it is promoted or replaced.
Removal and demotion release that recorded charge even if the resource grew
or shrank in place.

If gameplay needs L3 drop when L2 unloads, call Renderer `destroy*` explicitly — do not assume Manager unload tears down GPU.

### Authoring publication and acknowledgement (2026-10-22)

`refreshPublishedResources` explicitly refreshes published loose assets. It prepares
every resident CPU replacement before committing any, then notifies normalized
paths and known physical aliases. CPU decode failure keeps old entries and sends
no notification. This differs from the automatic watch path's unload-first policy.

`refreshPublishedResourcesWithReport` adds synchronous consumer outcomes without
changing the legacy bool's CPU meaning. `Updated` acknowledges one variant;
`Retained` means that consumer kept its prior resource; `Failed` means its complete
state is unknown. Unloaded paths need no forced upload (`NotResident`), unsupported
types are `NotHandled`, and a legacy void callback is `Unconfirmed`.
Consumer failure never rolls back published files or the completed CPU batch.

`setRefreshObserver` and `setOnHotReload` replace the same single slot. A reporting
registration returns a unique token; `clearRefreshObserver` only clears that token's
current slot. A copied executing callback may replace itself; later paths observe
the new registration. Registration, dispatch and cleanup are owner-thread-only,
not a concurrent destruction fence or a multi-consumer bus. Labels/diagnostics and
retained result counts are bounded as documented on the public setter.
Reports own no CPU resource pin or GPU lease. Both native D3D11/D3D12 validations
confirmed a CPU-valid 16385x1 replacement is retained on the GPU with matching
stable ids/context, old mip readbacks and Scene pixels; repaired files update on
retry. Later Editor source-warning isolation has its own acceptance scope.

## 3. Include boundary (game / ECS)

| May include | Must not include |
|-------------|------------------|
| `AYResource.h`, `interface/**`, `interface/AYResource/assetsDefs/I*.h` | `include/AYResource/assetsImpl/**` |
| Manager / Handle / Cache / AssetPath / Async / HotReload / Import / Cook headers | `include/AYResource/Loader/**`, `include/Converter/**` |

Exceptions (documented debt / bridge):

- `AYResource` itself + its unit tests
- `AYRenderer/src/detail/**` (L2→L3 bridge; prefer `IAY*` queries)
- Demos / unit tests outside production `src/` / `include/`
- Allowlisted production files in [`private-include-allowlist.txt`](private-include-allowlist.txt) (must shrink over time)

Enforced by `unittest/AYTest_PublicApiSurface.cpp` (compile umbrella + scan).

## 4. Quick checklist for PRs

1. Gameplay loads via `ResourceManager::load` / `createHandle`, not `ResourceRegistry` (production).
2. Renderer keeps opaque L3 handles; no long-lived L2 ownership in RRM.
3. Do not expect `unload`/`trim` to free GPU — use destroy or wait for hot-reload.
4. New `#include "assetsImpl/..."` in production modules fails CI unless allowlisted with justification.
