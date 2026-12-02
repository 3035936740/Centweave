# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Keep the pinned miniaudio header intact. Expose capture packet metadata in a build copy.
set(upstream "${DEPS}/miniaudio/miniaudio.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}")
file(SHA256 "${upstream}" miniaudio_hash)
if(NOT miniaudio_hash STREQUAL "ac7af4de748b7e26b777f37e01cee313a308a7296a3eb080e2906b320cc55c89")
 message(FATAL_ERROR "Recheck WASAPI capture continuity against the pinned miniaudio header")
endif()

file(READ "${upstream}" miniaudio_source)
set(field [=[            ma_uint32 mappedBufferCaptureLen;]=])
set(observer [=[
            /* Centweave modification (c) 2026 BingAlpha, MIT-0. */
            void (*cwOnCapturePacket)(void*, ma_uint32, ma_uint32, ma_uint64, ma_uint64);
            ma_bool32 cwCapturePacketClock;]=])
set(read_packet [=[            /* First just ask WASAPI for a data buffer. If it's not available, we'll wait for more. */
            hr = ma_IAudioCaptureClient_GetBuffer((ma_IAudioCaptureClient*)pDevice->wasapi.pCaptureClient, (BYTE**)&pDevice->wasapi.pMappedBufferCapture, &pDevice->wasapi.mappedBufferCaptureCap, &flags, NULL, NULL);]=])
set(read_position [=[            ma_uint64 capturePosition = 0, captureQpc = 0;
            hr = ma_IAudioCaptureClient_GetBuffer((ma_IAudioCaptureClient*)pDevice->wasapi.pCaptureClient, (BYTE**)&pDevice->wasapi.pMappedBufferCapture, &pDevice->wasapi.mappedBufferCaptureCap, &flags,
                pDevice->wasapi.cwOnCapturePacket != NULL ? &capturePosition : NULL,
                pDevice->wasapi.cwCapturePacketClock ? &captureQpc : NULL);]=])
set(packet [=[                /* We got a data buffer. Continue to the next loop iteration which will then read from the mapped pointer. */]=])
set(notify [=[                if (pDevice->wasapi.cwOnCapturePacket != NULL) {
                    pDevice->wasapi.cwOnCapturePacket(pDevice->pUserData, pDevice->wasapi.mappedBufferCaptureCap,
                        flags, capturePosition, captureQpc);
                }

]=])
# WASAPI shared-mode SRC can report native packet positions alongside
# client-rate frame counts. Keep duplex capture in the mix format so these
# quantities share a timebase, then let miniaudio convert for the caller.
# Playback and capture-only clients keep the upstream conversion policy.
set(capture_init [=[        result = ma_device_init_internal__wasapi(pDevice->pContext, (pConfig->deviceType == ma_device_type_loopback) ? ma_device_type_loopback : ma_device_type_capture, pDescriptorCapture->pDeviceID, &data);]=])
set(capture_native [=[        if (pConfig->deviceType == ma_device_type_duplex) {
            data.noAutoConvertSRC = MA_TRUE;
        }
]=])
set(reinit_src [=[    data.noAutoConvertSRC           = pDevice->wasapi.noAutoConvertSRC;]=])
set(reinit_capture_native [=[    data.noAutoConvertSRC           = pDevice->wasapi.noAutoConvertSRC ||
                                      (pDevice->type == ma_device_type_duplex && deviceType == ma_device_type_capture);]=])
# A pinned duplex endpoint does not use miniaudio's default stream routing.
# Forward loss of that endpoint without stopping or reopening from the COM callback.
set(endpoint_state [=[static HRESULT STDMETHODCALLTYPE ma_IMMNotificationClient_OnDeviceStateChanged(ma_IMMNotificationClient* pThis, const WCHAR* pDeviceID, DWORD dwNewState)
{
    ma_bool32 isThisDevice = MA_FALSE;
    ma_bool32 isCapture    = MA_FALSE;
    ma_bool32 isPlayback   = MA_FALSE;
]=])
set(endpoint_signal [=[static void cw_notify_fixed_duplex_endpoint_loss(ma_device* pDevice, const WCHAR* pDeviceID)
{
    if (pDevice->type != ma_device_type_duplex || pDeviceID == NULL || pDeviceID[0] == 0) {
        return;
    }
    if ((!pDevice->wasapi.allowCaptureAutoStreamRouting && ma_strcmp_WCHAR(pDevice->capture.id.wasapi, pDeviceID) == 0) ||
        (!pDevice->wasapi.allowPlaybackAutoStreamRouting && ma_strcmp_WCHAR(pDevice->playback.id.wasapi, pDeviceID) == 0)) {
        ma_device__on_notification(ma_device_notification_init(pDevice, ma_device_notification_type_interruption_began));
    }
}

]=])
set(endpoint_state_notify [=[
    if ((dwNewState & (MA_MM_DEVICE_STATE_NOTPRESENT | MA_MM_DEVICE_STATE_UNPLUGGED)) != 0) {
        cw_notify_fixed_duplex_endpoint_loss(pThis->pDevice, pDeviceID);
    }
]=])
set(endpoint_removed [=[static HRESULT STDMETHODCALLTYPE ma_IMMNotificationClient_OnDeviceRemoved(ma_IMMNotificationClient* pThis, const WCHAR* pDeviceID)
{
]=])
set(endpoint_removed_notify [=[    cw_notify_fixed_duplex_endpoint_loss(pThis->pDevice, pDeviceID);
]=])
foreach(anchor IN ITEMS field read_packet packet capture_init reinit_src endpoint_state endpoint_removed)
 string(FIND "${miniaudio_source}" "${${anchor}}" patch_offset)
 if(patch_offset EQUAL -1)
  message(FATAL_ERROR "Missing miniaudio capture continuity patch point ${anchor}")
 endif()
endforeach()
string(REPLACE "${field}" "${field}${observer}" miniaudio_source "${miniaudio_source}")
string(REPLACE "${read_packet}" "${read_position}" miniaudio_source "${miniaudio_source}")
string(REPLACE "${packet}" "${notify}${packet}" miniaudio_source "${miniaudio_source}")
string(REPLACE "${capture_init}" "${capture_native}${capture_init}" miniaudio_source "${miniaudio_source}")
string(REPLACE "${reinit_src}" "${reinit_capture_native}" miniaudio_source "${miniaudio_source}")
string(REPLACE "${endpoint_state}" "${endpoint_signal}${endpoint_state}${endpoint_state_notify}" miniaudio_source "${miniaudio_source}")
string(REPLACE "${endpoint_removed}" "${endpoint_removed}${endpoint_removed_notify}" miniaudio_source "${miniaudio_source}")
set(CW_MINIAUDIO_INCLUDE "${CMAKE_BINARY_DIR}/generated/miniaudio")
file(CONFIGURE OUTPUT "${CW_MINIAUDIO_INCLUDE}/miniaudio.h" CONTENT "${miniaudio_source}" @ONLY)
