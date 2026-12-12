#pragma once

#include <cstdint>

// The production backend is also compiled against the real HarmonyOS SDK.
struct OH_AudioStreamBuilder;
struct OH_AudioRenderer;
struct OH_AudioSessionManager;
enum OH_AudioStream_Result {
  AUDIOSTREAM_SUCCESS = 0, AUDIOSTREAM_ERROR_INVALID_PARAM = 1,
  AUDIOSTREAM_ERROR_ILLEGAL_STATE = 2, AUDIOSTREAM_ERROR_SYSTEM = 3
};
enum OH_AudioStream_Type { AUDIOSTREAM_TYPE_RENDERER = 1 };
enum OH_AudioStream_SampleFormat { AUDIOSTREAM_SAMPLE_S16LE = 1, AUDIOSTREAM_SAMPLE_F32LE = 4 };
enum OH_AudioStream_EncodingType { AUDIOSTREAM_ENCODING_TYPE_RAW = 0 };
enum OH_AudioStream_LatencyMode { AUDIOSTREAM_LATENCY_MODE_NORMAL = 0, AUDIOSTREAM_LATENCY_MODE_FAST = 1 };
enum OH_AudioStream_Usage { AUDIOSTREAM_USAGE_GAME = 11 };
enum OH_AudioStream_State {
  AUDIOSTREAM_STATE_PREPARED = 1, AUDIOSTREAM_STATE_RUNNING = 2,
  AUDIOSTREAM_STATE_STOPPED = 3
};
enum OH_AudioInterrupt_ForceType { AUDIOSTREAM_INTERRUPT_FORCE = 0 };
enum OH_AudioInterrupt_Hint {
  AUDIOSTREAM_INTERRUPT_HINT_NONE = 0, AUDIOSTREAM_INTERRUPT_HINT_RESUME = 1,
  AUDIOSTREAM_INTERRUPT_HINT_PAUSE = 2, AUDIOSTREAM_INTERRUPT_HINT_STOP = 3,
  AUDIOSTREAM_INTERRUPT_HINT_DUCK = 4, AUDIOSTREAM_INTERRUPT_HINT_UNDUCK = 5,
  AUDIOSTREAM_INTERRUPT_HINT_MUTE = 6, AUDIOSTREAM_INTERRUPT_HINT_UNMUTE = 7
};
enum OH_AudioStream_DeviceChangeReason { AUDIOSTREAM_DEVICE_CHANGE_REASON_NEW_DEVICE_AVAILABLE = 1 };
enum OH_AudioData_Callback_Result { AUDIO_DATA_CALLBACK_RESULT_VALID = 0, AUDIO_DATA_CALLBACK_RESULT_INVALID = -1 };
enum OH_AudioCommon_Result { AUDIOCOMMON_RESULT_SUCCESS = 0, AUDIOCOMMON_RESULT_ERROR_SYSTEM = 1 };
enum OH_AudioSession_Scene { AUDIO_SESSION_SCENE_MEDIA = 0 };
enum OH_AudioSession_ConcurrencyMode { CONCURRENCY_PAUSE_OTHERS = 3 };
struct OH_AudioSession_Strategy { OH_AudioSession_ConcurrencyMode concurrencyMode; };
using OH_AudioRenderer_OnWriteDataCallback = OH_AudioData_Callback_Result (*)(OH_AudioRenderer*, void*, void*, int32_t);
using OH_AudioRenderer_OnInterruptCallback = void (*)(OH_AudioRenderer*, void*, OH_AudioInterrupt_ForceType, OH_AudioInterrupt_Hint);
using OH_AudioRenderer_OnErrorCallback = void (*)(OH_AudioRenderer*, void*, OH_AudioStream_Result);
using OH_AudioRenderer_OutputDeviceChangeCallback = void (*)(OH_AudioRenderer*, void*, OH_AudioStream_DeviceChangeReason);

extern "C" {
OH_AudioStream_Result OH_AudioStreamBuilder_Create(OH_AudioStreamBuilder**, OH_AudioStream_Type);
OH_AudioStream_Result OH_AudioStreamBuilder_Destroy(OH_AudioStreamBuilder*);
OH_AudioStream_Result OH_AudioStreamBuilder_SetSamplingRate(OH_AudioStreamBuilder*, int32_t);
OH_AudioStream_Result OH_AudioStreamBuilder_SetChannelCount(OH_AudioStreamBuilder*, int32_t);
OH_AudioStream_Result OH_AudioStreamBuilder_SetSampleFormat(OH_AudioStreamBuilder*, OH_AudioStream_SampleFormat);
OH_AudioStream_Result OH_AudioStreamBuilder_SetEncodingType(OH_AudioStreamBuilder*, OH_AudioStream_EncodingType);
OH_AudioStream_Result OH_AudioStreamBuilder_SetLatencyMode(OH_AudioStreamBuilder*, OH_AudioStream_LatencyMode);
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererInfo(OH_AudioStreamBuilder*, OH_AudioStream_Usage);
OH_AudioStream_Result OH_AudioStreamBuilder_SetFrameSizeInCallback(OH_AudioStreamBuilder*, int32_t);
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererWriteDataCallback(OH_AudioStreamBuilder*, OH_AudioRenderer_OnWriteDataCallback, void*);
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererInterruptCallback(OH_AudioStreamBuilder*, OH_AudioRenderer_OnInterruptCallback, void*);
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererErrorCallback(OH_AudioStreamBuilder*, OH_AudioRenderer_OnErrorCallback, void*);
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererOutputDeviceChangeCallback(OH_AudioStreamBuilder*, OH_AudioRenderer_OutputDeviceChangeCallback, void*);
OH_AudioStream_Result OH_AudioStreamBuilder_GenerateRenderer(OH_AudioStreamBuilder*, OH_AudioRenderer**);
OH_AudioStream_Result OH_AudioRenderer_GetSamplingRate(OH_AudioRenderer*, int32_t*);
OH_AudioStream_Result OH_AudioRenderer_GetChannelCount(OH_AudioRenderer*, int32_t*);
OH_AudioStream_Result OH_AudioRenderer_GetSampleFormat(OH_AudioRenderer*, OH_AudioStream_SampleFormat*);
OH_AudioStream_Result OH_AudioRenderer_GetFrameSizeInCallback(OH_AudioRenderer*, int32_t*);
OH_AudioStream_Result OH_AudioRenderer_GetLatencyMode(OH_AudioRenderer*, OH_AudioStream_LatencyMode*);
OH_AudioStream_Result OH_AudioRenderer_GetCurrentState(OH_AudioRenderer*, OH_AudioStream_State*);
OH_AudioStream_Result OH_AudioRenderer_Start(OH_AudioRenderer*);
OH_AudioStream_Result OH_AudioRenderer_Stop(OH_AudioRenderer*);
OH_AudioStream_Result OH_AudioRenderer_Release(OH_AudioRenderer*);
OH_AudioCommon_Result OH_AudioManager_GetAudioSessionManager(OH_AudioSessionManager**);
bool OH_AudioSessionManager_IsAudioSessionActivated(OH_AudioSessionManager*);
OH_AudioCommon_Result OH_AudioSessionManager_SetScene(OH_AudioSessionManager*, OH_AudioSession_Scene);
OH_AudioCommon_Result OH_AudioSessionManager_ActivateAudioSession(OH_AudioSessionManager*, const OH_AudioSession_Strategy*);
OH_AudioCommon_Result OH_AudioSessionManager_DeactivateAudioSession(OH_AudioSessionManager*);
}
