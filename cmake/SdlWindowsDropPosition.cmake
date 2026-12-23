# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Generate an identified zlib-licensed derivative of the pinned SDL source.
function(cw_patch_sdl_windows_drop_position)
 set(source_dir "${DEPS}/sdl/src/video/windows")
 set(upstream "${source_dir}/SDL_windowsevents.c")
 file(SHA256 "${upstream}" source_hash)
 if(NOT source_hash STREQUAL "e18c859aec38e658f0c44a986c4ff19a5eb0ca82b6c274013ee18d5f5d602b7e")
  message(FATAL_ERROR "Recheck the WM_DROPFILES patch against this SDL source")
 endif()

 file(READ "${upstream}" original)
 set(anchor [=[        UINT count = DragQueryFile(drop, 0xFFFFFFFF, NULL, 0);]=])
 set(patch [=[        /* Centweave modification (c) 2026 BingAlpha, zlib license.
         * Match the OLE drop path by publishing the client point first. */
        POINT point;
        if (!DragQueryPoint(drop, &point)) {
            DragFinish(drop);
            return 0;
        }
        SDL_SendDropPosition(data->window, point.x, point.y);
]=])
 string(REPLACE "${anchor}" "${patch}${anchor}" patched "${original}")
 if(patched STREQUAL original)
  message(FATAL_ERROR "SDL WM_DROPFILES patch point was not found")
 endif()
 set(output "${CMAKE_BINARY_DIR}/generated/sdl/SDL_windowsevents.c")
 file(CONFIGURE OUTPUT "${output}" CONTENT "${patched}" @ONLY)

 get_target_property(sources SDL3-static SOURCES)
 list(FIND sources "${upstream}" source_index)
 if(source_index EQUAL -1)
  message(FATAL_ERROR "SDL static target does not contain the pinned Windows event source")
 endif()
 list(REMOVE_AT sources ${source_index})
 list(APPEND sources "${output}")
 set_property(TARGET SDL3-static PROPERTY SOURCES "${sources}")
 set_property(SOURCE "${output}" TARGET_DIRECTORY SDL3-static APPEND PROPERTY INCLUDE_DIRECTORIES "${source_dir}")
endfunction()
cw_patch_sdl_windows_drop_position()

function(cw_patch_sdl_windows_ole_drop)
 set(source_dir "${DEPS}/sdl/src/video/windows")
 set(upstream "${source_dir}/SDL_windowswindow.c")
 file(SHA256 "${upstream}" source_hash)
 if(NOT source_hash STREQUAL "00b777a464cf129991ecbf0eecd0f0174a9e1d57134cbb025350098343ec3077")
  message(FATAL_ERROR "Recheck the OLE drop patch against this SDL source")
 endif()
 file(READ "${upstream}" original)
 set(anchor [=[        SDL_LogTrace(SDL_LOG_CATEGORY_INPUT,
                     ". In Drop at %ld, %ld => nil, nil", pt.x, pt.y);
    }

    {
        IEnumFORMATETC *pEnumFormatEtc;]=])
 set(replacement [=[        /* Centweave modification (c) 2026 BingAlpha, zlib license.
         * Finish an active gesture without publishing files at the last point. */
        *pdwEffect = DROPEFFECT_NONE;
        if (target->window->is_dropping) {
            SDL_SendDropComplete(target->window);
        }
        return S_OK;
    }

    {
        IEnumFORMATETC *pEnumFormatEtc;]=])
 string(REPLACE "${anchor}" "${replacement}" patched "${original}")
 if(patched STREQUAL original)
  message(FATAL_ERROR "SDL OLE drop location patch point was not found")
 endif()
 # ScreenToClient also converts points outside the client area. The OLE
 # target is registered for the HWND, including its title bar and borders.
 set(enter_decl "static STDMETHODIMP SDLDropTarget_DragEnter(")
 set(client_helpers [=[
/* Centweave modification (c) 2026 BingAlpha, zlib license. */
static bool CW_WindowsOleClientPoint(SDLDropTarget *target, POINT *point)
{
    RECT area;
    return ScreenToClient(target->hwnd, point) &&
           GetClientRect(target->hwnd, &area) && PtInRect(&area, *point);
}

static void CW_EndWindowsOleHover(SDLDropTarget *target)
{
    if (target->window->is_dropping) {
        SDL_SendDropComplete(target->window);
    }
}

]=])
 string(REPLACE "${enter_decl}" "${client_helpers}${enter_decl}" patched "${patched}")
 string(REPLACE "ScreenToClient(target->hwnd, &pnt)" "CW_WindowsOleClientPoint(target, &pnt)" patched "${patched}")
 set(enter_failure [=[
        SDL_LogTrace(SDL_LOG_CATEGORY_INPUT,
                     ". In DragEnter at %ld, %ld => nil, nil", pt.x, pt.y);
]=])
 set(over_failure [=[
        SDL_LogTrace(SDL_LOG_CATEGORY_INPUT,
                     ". In DragOver at %ld, %ld => nil, nil", pt.x, pt.y);
]=])
 set(leave_active [=[
                 ". In DragLeave");
    SDL_SendDropComplete(target->window);
]=])
 foreach(site IN ITEMS enter_failure over_failure leave_active)
  string(FIND "${patched}" "${${site}}" at)
  if(at LESS 0)
   message(FATAL_ERROR "SDL OLE client boundary patch point was not found: ${site}")
  endif()
 endforeach()
 set(enter_rejected [=[
        *pdwEffect = DROPEFFECT_NONE;
]=])
 set(over_rejected [=[
        *pdwEffect = DROPEFFECT_NONE;
        CW_EndWindowsOleHover(target);
]=])
 set(leave_finished [=[
                 ". In DragLeave");
    CW_EndWindowsOleHover(target);
]=])
 string(REPLACE "${enter_failure}" "${enter_rejected}" patched "${patched}")
 string(REPLACE "${over_failure}" "${over_rejected}" patched "${patched}")
 string(REPLACE "${leave_active}" "${leave_finished}" patched "${patched}")
 set(anchor [=[                } else {
                    SDL_LogTrace(SDL_LOG_CATEGORY_INPUT,
                                 ". In Drop, Supported format is %08x, Predefined", fetc.cfFormat);
                }
            }
        }]=])
 set(replacement [=[                } else {
                    SDL_LogTrace(SDL_LOG_CATEGORY_INPUT,
                                 ". In Drop, Supported format is %08x, Predefined", fetc.cfFormat);
                }
                /* Centweave modification (c) 2026 BingAlpha, zlib license. */
                CoTaskMemFree(fetc.ptd);
            }
            pEnumFormatEtc->lpVtbl->Release(pEnumFormatEtc);
        }]=])
 string(REPLACE "${anchor}" "${replacement}" updated "${patched}")
 if(updated STREQUAL patched)
  message(FATAL_ERROR "SDL OLE drop enumerator patch point was not found")
 endif()
 # Prefer Shell file selections when a source also publishes plain text.
 # Keep the upstream URI-list and text fallback handlers.
 set(file_start [=[
    {
        FORMATETC fetc;
        fetc.cfFormat = CF_HDROP;]=])
 set(text_start [=[
    {
        FORMATETC fetc;
        fetc.cfFormat = target->format_text;]=])
 set(drop_end [=[

    SDL_SendDropComplete(target->window);
    return S_OK;
}]=])
 # Bracket arguments discard their opening newline. Keep the separators
 # in the moved block so the original dispatch stays readable.
 string(FIND "${updated}" "${file_start}" file_at)
 string(FIND "${updated}" "${text_start}" text_at)
 if(file_at EQUAL -1 OR text_at EQUAL -1 OR file_at LESS text_at)
  message(FATAL_ERROR "SDL OLE file/text format patch points were not found")
 endif()
 string(SUBSTRING "${updated}" ${file_at} -1 file_and_after)
 string(FIND "${file_and_after}" "${drop_end}" file_length)
 if(file_length EQUAL -1)
  message(FATAL_ERROR "SDL OLE file format block end was not found")
 endif()
 string(SUBSTRING "${file_and_after}" 0 ${file_length} file_block)
 string(REPLACE "${file_block}" "" updated "${updated}")
 set(preferred [=[    /* Centweave modification (c) 2026 BingAlpha, zlib license.
     * A Shell file selection may also expose plain text. */]=])
 string(REPLACE "${text_start}" "${preferred}\n${file_block}\n\n${text_start}" updated "${updated}")
 # Import leaves the source in place. Only advertise COPY if the source
 # offers it, both for pointer feedback and at the final release.
 string(REGEX MATCHALL "\\*pdwEffect = DROPEFFECT_COPY" copy_sites "${updated}")
 list(LENGTH copy_sites copy_count)
 if(NOT copy_count EQUAL 3)
  message(FATAL_ERROR "SDL OLE copy effect patch points were not found")
 endif()
 set(copy_gate [=[    /* Centweave modification (c) 2026 BingAlpha, zlib license. */
    if (!pdwEffect) {
        return E_INVALIDARG;
    }
    *pdwEffect &= DROPEFFECT_COPY;
    if (!*pdwEffect) {
        return S_OK;
    }]=])
 string(REPLACE "    *pdwEffect = DROPEFFECT_COPY;" "${copy_gate}" updated "${updated}")
 # OLE supplies the modifier snapshot for the actual release, while SDL's
 # drop-complete event has no modifier field. Expose it only while emitting
 # that event on the owner's main thread, for the synchronous event watcher.
 set(drop_start "static STDMETHODIMP SDLDropTarget_Drop(")
 string(FIND "${updated}" "${drop_start}" drop_at)
 string(FIND "${updated}" "static void *vtDropTarget[] = {" drop_after)
 if(drop_at LESS 0 OR drop_after LESS drop_at)
  message(FATAL_ERROR "SDL OLE completion patch points were not found")
 endif()
 math(EXPR drop_length "${drop_after}-${drop_at}")
 string(SUBSTRING "${updated}" ${drop_at} ${drop_length} drop_body)
 set(reject_release [=[    if (!*pdwEffect) {
        if (target->window->is_dropping) {
            SDL_SendDropComplete(target->window);
        }
        return S_OK;
    }]=])
 string(REPLACE "    if (!*pdwEffect) {\n        return S_OK;\n    }" "${reject_release}" drop_release "${drop_body}")
 string(REPLACE "SDL_SendDropComplete(target->window);" "CW_CompleteWindowsOleDrop(target->window, grfKeyState);" drop_keys "${drop_release}")
 set(key_bridge [=[
/* Centweave modification (c) 2026 BingAlpha, zlib license. */
static SDL_WindowID cw_ole_completion_window;
static bool cw_ole_completion_alt;

bool CW_WindowsOleDropAlt(SDL_WindowID window, bool *alt)
{
    if (!SDL_IsMainThread() || !window || cw_ole_completion_window != window) {
        return false;
    }
    *alt = cw_ole_completion_alt;
    return true;
}

static void CW_CompleteWindowsOleDrop(SDL_Window *window, DWORD key_state)
{
    if (!SDL_IsMainThread()) {
        SDL_SendDropComplete(window);
        return;
    }
    SDL_WindowID previous_window = cw_ole_completion_window;
    bool previous_alt = cw_ole_completion_alt;
    cw_ole_completion_window = window->id;
    cw_ole_completion_alt = (key_state & MK_ALT) != 0;
    SDL_SendDropComplete(window);
    cw_ole_completion_window = previous_window;
    cw_ole_completion_alt = previous_alt;
}

]=])
 string(REPLACE "${drop_body}" "${key_bridge}${drop_keys}" updated "${updated}")
 # Let the hidden-window regression call the registered SDL target with a
 # Shell data object without starting a global mouse gesture.
 string(APPEND updated [=[

/* Centweave modification (c) 2026 BingAlpha, zlib license. */
HRESULT CW_TestWindowsOleDrop(SDL_Window *window, IDataObject *files, POINTL screen, DWORD key_state, DWORD *effect)
{
    SDLDropTarget *target = window->internal->drop_target;
    if (!target) {
        return E_UNEXPECTED;
    }
    return SDLDropTarget_Drop(target, files, key_state, screen, effect);
}

HRESULT CW_TestWindowsOleLeave(SDL_Window *window)
{
    SDLDropTarget *target = window->internal->drop_target;
    return target ? SDLDropTarget_DragLeave(target) : E_UNEXPECTED;
}

HRESULT CW_TestWindowsOleHover(SDL_Window *window, IDataObject *files, POINTL enter_point, POINTL over_point, DWORD key_state, DWORD *enter, DWORD *over)
{
    SDLDropTarget *target = window->internal->drop_target;
    if (!target) {
        return E_UNEXPECTED;
    }
    HRESULT result = SDLDropTarget_DragEnter(target, files, key_state, enter_point, enter);
    if (FAILED(result)) {
        return result;
    }
    return SDLDropTarget_DragOver(target, key_state, over_point, over);
}
]=])
 # A maximized borderless window uses the entire monitor work area in
 # WM_NCCALCSIZE. Reusing the old client origin as its new outer origin
 # clips the custom caption by exactly the height of the native caption.
 set(frame_anchor [=[    WIN_SetWindowPositionInternal(window, data->copybits_flag | SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE, SDL_WINDOWRECT_CURRENT);
    data->in_border_change = false;]=])
 set(frame_replacement [=[    /* Centweave modification (c) 2026 BingAlpha, zlib license.
     * Keep the maximized HWND bounds while Windows recalculates its frame. */
    UINT flags = data->copybits_flag | SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE;
    if (IsZoomed(hwnd) && !IsIconic(hwnd) && !(window->flags & SDL_WINDOW_FULLSCREEN)) {
        flags |= SWP_NOMOVE | SWP_NOSIZE;
    }
    WIN_SetWindowPositionInternal(window, flags, SDL_WINDOWRECT_CURRENT);
    data->in_border_change = false;]=])
 string(REPLACE "${frame_anchor}" "${frame_replacement}" with_frame "${updated}")
 if(with_frame STREQUAL updated)
  message(FATAL_ERROR "SDL maximized window frame patch point was not found")
 endif()
 set(output "${CMAKE_BINARY_DIR}/generated/sdl/SDL_windowswindow.c")
 file(CONFIGURE OUTPUT "${output}" CONTENT "${with_frame}" @ONLY)
 get_target_property(sources SDL3-static SOURCES)
 list(FIND sources "${upstream}" source_index)
 if(source_index EQUAL -1)
  message(FATAL_ERROR "SDL static target does not contain the pinned Windows window source")
 endif()
 list(REMOVE_AT sources ${source_index})
 list(APPEND sources "${output}")
 set_property(TARGET SDL3-static PROPERTY SOURCES "${sources}")
 set_property(SOURCE "${output}" TARGET_DIRECTORY SDL3-static APPEND PROPERTY INCLUDE_DIRECTORIES "${source_dir}")
endfunction()
cw_patch_sdl_windows_ole_drop()
