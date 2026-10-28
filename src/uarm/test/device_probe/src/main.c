#include <PalmOS.h>
#include <VFSMgr.h>

#include "resource.h"

#define REPORT_SIZE 192
#ifdef PROBE_NATIVE_AUDIO
#define REPORT_NAME "uARM Native Audio Results"
#else
#define REPORT_NAME "uARM Probe Results"
#endif
#define WAVES_NAME "uARM Probe Waves"
#define REPORT_CREATOR 'CpT1'
#define MAX_STROKES 8

typedef struct {
    UInt8 data[REPORT_SIZE];
    UInt16 strokeCount;
    UInt16 moveCount;
    Int16 downX, downY;
    Int16 firstMoveX, firstMoveY;
    Boolean alarmReported;
} ProbeState;

#ifndef PROBE_NATIVE_AUDIO
static void Put16(UInt8 *p, UInt16 value) {
    p[0] = value >> 8;
    p[1] = value;
}
#endif

static void Put32(UInt8 *p, UInt32 value) {
    p[0] = value >> 24;
    p[1] = value >> 16;
    p[2] = value >> 8;
    p[3] = value;
}

#ifdef PROBE_SD_ONLY
// Run only on a mounted volume. The host supplies a disposable card copy;
// create a unique file and retain it so the host can verify persisted bytes.
static Err RunSdChecks(void) {
    const Char *name = "uARM SD Probe Results";
    LocalID id = DmFindDatabase(0, name);
    if (id) {
        Err err = DmDeleteDatabase(0, id);
        if (err != errNone) return err;
    }
    UInt32 iterator = vfsIteratorStart;
    UInt16 volume;
    Err err = VFSVolumeEnumerate(&volume, &iterator);
    if (err != errNone) return err;
    Char path[32];
    StrCopy(path, "/C0000000.BIN");
    for (UInt16 i = 0; i < 7; ++i)
        path[8 - i] = "0123456789ABCDEF"[((UInt32)PROBE_SD_NONCE >> (4 * i)) & 15];
    FileRef file;
    err = VFSFileCreate(volume, path);
    const Boolean created = err == errNone;
    if (!created && err != vfsErrFileAlreadyExists) return err;
    const UInt32 size = 16384 + 17;
    UInt8 buffer[513];
    Err closeErr;
    if (created) {
        err = VFSFileOpen(volume, path, vfsModeWrite, &file);
        if (err != errNone) return err;
        for (UInt32 offset = 0; offset < size && err == errNone;) {
            UInt32 count = size - offset, actual = 0;
            if (count > sizeof(buffer)) count = sizeof(buffer);
            for (UInt32 i = 0; i < count; ++i)
                buffer[i] = (UInt8)(((offset + i) * 37) ^ ((offset + i) >> 8) ^ 0xa5);
            err = VFSFileWrite(file, count, buffer, &actual);
            if (err == errNone && actual != count) err = vfsErrFileGeneric;
            offset += count;
        }
        closeErr = VFSFileClose(file);
        if (err == errNone) err = closeErr;
        if (err != errNone) return err;
    }
    err = VFSFileOpen(volume, path, vfsModeRead, &file);
    if (err != errNone) return err;
    UInt32 actualSize = 0;
    err = VFSFileSize(file, &actualSize);
    if (err == errNone && actualSize != size) err = vfsErrFileGeneric;
    for (UInt32 offset = 0; offset < size && err == errNone;) {
        UInt32 count = size - offset, actual = 0;
        if (count > sizeof(buffer)) count = sizeof(buffer);
        err = VFSFileRead(file, count, buffer, &actual);
        if (err == errNone && actual != count) err = vfsErrFileGeneric;
        for (UInt32 i = 0; i < actual && err == errNone; ++i)
            if (buffer[i] != (UInt8)(((offset + i) * 37) ^ ((offset + i) >> 8) ^ 0xa5))
                err = vfsErrFileGeneric;
        offset += count;
    }
    closeErr = VFSFileClose(file);
    if (err == errNone) err = closeErr;
    if (err != errNone) return err;

    // Persist an independent report, so a timeout cannot be mistaken for success.
    err = DmCreateDatabase(0, name, REPORT_CREATOR, 'DATA', false);
    if (err != errNone) return err;
    DmOpenRef db = DmOpenDatabase(0, DmFindDatabase(0, name), dmModeReadWrite);
    if (!db) return DmGetLastErr();
    UInt16 index = dmMaxRecordIndex;
    MemHandle record = DmNewRecord(db, &index, 48);
    UInt8 report[48];
    MemSet(report, sizeof(report), 0);
    MemMove(report, "CPS1", 4);
    Put32(report + 4, size);
    StrCopy((Char *)report + 8, path);
    Put32(report + 40, PROBE_SD_NONCE);
    Put32(report + 44, created);
    void *target = record ? MemHandleLock(record) : 0;
    err = target ? DmWrite(target, 0, report, sizeof(report)) : memErrNotEnoughSpace;
    if (target) MemHandleUnlock(record);
    if (record) DmReleaseRecord(db, index, err == errNone);
    DmCloseDatabase(db);
    return err;
}
#endif

static Err WriteReport(const ProbeState *state) {
    LocalID id = DmFindDatabase(0, REPORT_NAME);
    if (!id) {
        Err err = DmCreateDatabase(0, REPORT_NAME, REPORT_CREATOR, 'DATA', false);
        if (err != errNone) return err;
        id = DmFindDatabase(0, REPORT_NAME);
    }
    DmOpenRef db = DmOpenDatabase(0, id, dmModeReadWrite);
    if (!db) return DmGetLastErr();
    UInt16 index = DmNumRecords(db) ? 0 : dmMaxRecordIndex;
    MemHandle record = index == 0 ? DmGetRecord(db, index) : DmNewRecord(db, &index, REPORT_SIZE);
    if (record && MemHandleSize(record) != REPORT_SIZE) {
        DmReleaseRecord(db, index, false);
        Err err = DmRemoveRecord(db, index);
        if (err != errNone) {
            DmCloseDatabase(db);
            return err;
        }
        index = dmMaxRecordIndex;
        record = DmNewRecord(db, &index, REPORT_SIZE);
    }
    if (!record) {
        Err err = DmGetLastErr();
        DmCloseDatabase(db);
        return err;
    }
    void *data = MemHandleLock(record);
    Err err = data ? DmWrite(data, 0, state->data, REPORT_SIZE) : memErrNotEnoughSpace;
    if (data) MemHandleUnlock(record);
    DmReleaseRecord(db, index, err == errNone);
    DmCloseDatabase(db);
    return err;
}

#ifdef PROBE_NATIVE_AUDIO
static void PlayNativeWave(ProbeState *state) {
    // Four seconds of 500 Hz unsigned 8-bit PCM. Use the public resource API
    // directly, without the emulator's SndPlaySystemSound compatibility path.
    const UInt8 header[44] = {
        'R','I','F','F',0x24,0x7d,0,0,'W','A','V','E',
        'f','m','t',' ',16,0,0,0,1,0,1,0,
        0x40,0x1f,0,0,0x40,0x1f,0,0,1,0,8,0,
        'd','a','t','a',0,0x7d,0,0
    };
    UInt8 *wave = MemPtrNew(32000UL + sizeof(header));
    ++state->strokeCount;
    Put32(state->data + 8, state->strokeCount);
    Put32(state->data + 12, 1); // entering native playback
    Put32(state->data + 16, 0xffffffffUL);
    Put32(state->data + 24, 0);
    Put32(state->data + 28, SysTicksPerSecond());
    FrmCopyTitle(FrmGetActiveForm(), "Native WAV playing");
    FrmDrawForm(FrmGetActiveForm());
    if (WriteReport(state) != errNone) {
        if (wave) MemPtrFree(wave);
        return;
    }
    Err err = memErrNotEnoughSpace;
    UInt32 start = TimGetTicks();
    if (wave) {
        MemMove(wave, header, sizeof(header));
        for (UInt32 i = 0; i < 32000; ++i) wave[44 + i] = (i & 8) ? 192 : 64;
        err = SndPlayResource(wave, 1024, sndFlagSync);
        MemPtrFree(wave);
    }
    Put32(state->data + 12, 2); // returned to the caller
    Put32(state->data + 16, err);
    Put32(state->data + 20, start);
    Put32(state->data + 24, TimGetTicks() - start);
    WriteReport(state);
    FrmCopyTitle(FrmGetActiveForm(), "Native WAV complete");
    FrmDrawForm(FrmGetActiveForm());
}
#endif

#if !defined(PROBE_SD_ONLY) && !defined(PROBE_NATIVE_AUDIO)
static Err ExportWaveResources(void) {
    LocalID id = DmFindDatabase(0, WAVES_NAME);
    Err err = id ? DmDeleteDatabase(0, id) : errNone;
    if (err != errNone) return err;
    err = DmCreateDatabase(0, WAVES_NAME, REPORT_CREATOR, 'DATA', false);
    if (err != errNone) return err;
    DmOpenRef db = DmOpenDatabase(0, DmFindDatabase(0, WAVES_NAME), dmModeReadWrite);
    if (!db) return DmGetLastErr();

    for (UInt16 sound = 1; sound <= 7; ++sound) {
        MemHandle resource = DmGetResource('wave', 9999 + sound);
        UInt32 size = resource ? MemHandleSize(resource) : 0;
        void *source = resource ? MemHandleLock(resource) : 0;
        if ((resource && !source) || size > 60000) {
            if (source) MemHandleUnlock(resource);
            if (resource) DmReleaseResource(resource);
            DmCloseDatabase(db);
            return sndErrMemory;
        }
        UInt16 index = dmMaxRecordIndex;
        MemHandle record = DmNewRecord(db, &index, size + 6);
        void *target = record ? MemHandleLock(record) : 0;
        UInt8 header[6];
        Put16(header, sound);
        Put32(header + 2, size);
        err = target ? DmWrite(target, 0, header, sizeof(header)) : memErrNotEnoughSpace;
        if (err == errNone && size) err = DmWrite(target, sizeof(header), source, size);
        if (target) MemHandleUnlock(record);
        if (record) DmReleaseRecord(db, index, err == errNone);
        if (source) MemHandleUnlock(resource);
        if (resource) DmReleaseResource(resource);
        if (err != errNone) {
            DmCloseDatabase(db);
            return err;
        }
    }
    DmCloseDatabase(db);
    return errNone;
}

static void RunSoundChecks(ProbeState *state) {
    const UInt32 originalSystem = PrefGetPreference(prefSysSoundVolume);
    const UInt32 originalAlarm = PrefGetPreference(prefAlarmSoundVolume);
    const UInt32 ticksPerSecond = SysTicksPerSecond();

    // Leave identifiable gaps in the captured host audio between each tone.
    PrefSetPreference(prefSysSoundVolume, 0);
    PrefSetPreference(prefAlarmSoundVolume, 0);
    SysTaskDelay(ticksPerSecond);
    SndPlaySystemSound(sndClick);
    SysTaskDelay(ticksPerSecond);
    PrefSetPreference(prefSysSoundVolume, 16);
    SndPlaySystemSound(sndClick);
    SysTaskDelay(ticksPerSecond);
    PrefSetPreference(prefSysSoundVolume, 64);
    SndPlaySystemSound(sndClick);
    SysTaskDelay(ticksPerSecond);

    UInt32 start = TimGetTicks();
    SndPlaySystemSound(sndAlarm);
    Put32(state->data + 8, TimGetTicks() - start);

    PrefSetPreference(prefAlarmSoundVolume, 32);
    start = TimGetTicks();
    SndPlaySystemSound(sndAlarm);
    Put32(state->data + 12, TimGetTicks() - start);
    // Exercise every other ROM system-sound resource at full volume.
    const SndSysBeepType sounds[] = {sndInfo, sndWarning, sndError, sndStartUp, sndConfirmation};
    // Host audio buffering can outlast the guest's synchronous alarm call.
    SysTaskDelay(ticksPerSecond);
    for (UInt16 i = 0; i < sizeof(sounds) / sizeof(sounds[0]); ++i) {
        SndPlaySystemSound(sounds[i]);
        SysTaskDelay(ticksPerSecond * 3 / 4);
    }
    Put32(state->data + 4, ticksPerSecond);
    Put32(state->data + 16, PrefGetPreference(prefSysSoundVolume));
    Put32(state->data + 20, PrefGetPreference(prefAlarmSoundVolume));
    PrefSetPreference(prefSysSoundVolume, originalSystem);
    PrefSetPreference(prefAlarmSoundVolume, originalAlarm);
    Put32(state->data + 24, PrefGetPreference(prefSysSoundVolume));
    Put32(state->data + 28, PrefGetPreference(prefAlarmSoundVolume));
    Put32(state->data + 32, originalSystem);
    Put32(state->data + 36, originalAlarm);
}

static void RunMidiChecks(ProbeState *state) {
    // Format 0, 120 BPM, two half-second notes (A4 and E5). Palm OS's MIDI
    // fallback should start and stop the corresponding low-level tones.
    UInt8 smf[] = {
        0x4d, 0x54, 0x68, 0x64, 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        0x4d, 0x54, 0x72, 0x6b, 0, 0, 0, 30,
        0, 0xff, 0x51, 3, 0x07, 0xa1, 0x20,
        0, 0xc0, 0,
        0, 0x90, 69, 127,
        96, 0x80, 69, 0,
        0, 0x90, 76, 127,
        96, 0x80, 76, 0,
        0, 0xff, 0x2f, 0
    };
    SndSmfOptionsType options;
    MemSet(&options, sizeof(options), 0);
    options.dwEndMilliSec = sndSmfPlayAllMilliSec;
    options.amplitude = 16;
    SysTaskDelay(SysTicksPerSecond() / 2);
    UInt32 start = TimGetTicks();
    Err err = SndPlaySmf(0, sndSmfCmdPlay, smf, &options, 0, 0, false);
    Put16(state->data + 42, err);
    Put32(state->data + 44, TimGetTicks() - start);
}

static void ScheduleAlarm(ProbeState *state) {
    UInt16 card;
    LocalID app;
    for (UInt16 i = 1; i <= 5; ++i) FtrUnregister(REPORT_CREATOR, i);
    Err err = SysCurAppDatabase(&card, &app);
    if (err == errNone) err = AlmSetAlarm(card, app, 0x1234, TimGetSeconds() + 3, false);
    Put32(state->data + 128, err);
}
#endif

#ifndef PROBE_NATIVE_AUDIO
static void RecordScheduledAlarm(ProbeState *state) {
    UInt32 elapsed, value;
    if (state->alarmReported || FtrGet(REPORT_CREATOR, 3, &elapsed) != errNone) return;
    if (FtrGet(REPORT_CREATOR, 1, &value) == errNone) Put32(state->data + 132, value);
    if (FtrGet(REPORT_CREATOR, 2, &value) == errNone) Put32(state->data + 136, value);
    Put32(state->data + 140, elapsed);
    if (FtrGet(REPORT_CREATOR, 4, &value) == errNone) Put32(state->data + 144, value);
    if (FtrGet(REPORT_CREATOR, 5, &value) == errNone) Put32(state->data + 148, value);
    state->alarmReported = true;
    WriteReport(state);
}
#endif

static Boolean MainFormHandleEvent(EventPtr eventP) {
    if (eventP->eType == frmOpenEvent) {
        FrmDrawForm(FrmGetActiveForm());
        return true;
    }
    if (eventP->eType == ctlSelectEvent && eventP->data.ctlSelect.controlID == DoneButton) {
        EventType stop;
        MemSet(&stop, sizeof(stop), 0);
        stop.eType = appStopEvent;
        EvtAddEventToQueue(&stop);
        return true;
    }
    return false;
}

static Boolean AppHandleEvent(EventPtr eventP) {
    if (eventP->eType != frmLoadEvent) return false;
    FormType *form = FrmInitForm(eventP->data.frmLoad.formID);
    if (!form) return false;
    FrmSetActiveForm(form);
    FrmSetEventHandler(form, MainFormHandleEvent);
    return true;
}

#ifndef PROBE_NATIVE_AUDIO
static void RecordPenEvent(ProbeState *state, const EventType *event) {
    if (event->eType == penDownEvent) {
        state->downX = event->screenX;
        state->downY = event->screenY;
        state->moveCount = 0;
        state->firstMoveX = state->firstMoveY = -1;
        // Applications that draw continuously often poll the current pen
        // position while it is down, rather than waiting for move events.
        Int16 lastX = state->downX, lastY = state->downY;
        for (UInt32 i = 0; i < 2 * SysTicksPerSecond(); ++i) {
            Int16 x, y;
            Boolean down;
            EvtGetPen(&x, &y, &down);
            if (!down) break;
            if (x != lastX || y != lastY) {
                ++state->moveCount;
                if (state->firstMoveX == -1 &&
                    (x < state->downX - 2 || x > state->downX + 2 ||
                     y < state->downY - 2 || y > state->downY + 2)) {
                    state->firstMoveX = x;
                    state->firstMoveY = y;
                }
                lastX = x;
                lastY = y;
            }
            SysTaskDelay(1);
        }
    } else if (event->eType == penMoveEvent) {
        ++state->moveCount;
    } else if (event->eType == penUpEvent && state->strokeCount < MAX_STROKES) {
        UInt16 index = state->strokeCount++;
        UInt8 *entry = state->data + 48 + 10 * index;
        Put16(entry, state->downX);
        Put16(entry + 2, state->downY);
        Put16(entry + 4, event->screenX);
        Put16(entry + 6, event->screenY);
        Put16(entry + 8, state->moveCount);
        Put16(state->data + 160 + 4 * index, state->firstMoveX);
        Put16(state->data + 162 + 4 * index, state->firstMoveY);
        Put16(state->data + 40, state->strokeCount);
        WriteReport(state);
        if (index == 0 && state->downX >= 23 && state->downX <= 27 &&
            state->downY >= 48 && state->downY <= 52) {
            // The host sends the next tap while this asynchronous ROM sound
            // is playing, so it can verify that input keeps working.
            UInt32 original = PrefGetPreference(prefSysSoundVolume);
            PrefSetPreference(prefSysSoundVolume, 64);
            SndPlaySystemSound(sndStartUp);
            PrefSetPreference(prefSysSoundVolume, original);
        }
    }
}
#endif

UInt32 PilotMain(UInt16 command, void *commandPBP, UInt16 launchFlags) {
    (void)commandPBP;
    (void)launchFlags;
    if (command == sysAppLaunchCmdAlarmTriggered) {
        FtrSet(REPORT_CREATOR, 1, 1);
        return errNone;
    }
    if (command == sysAppLaunchCmdDisplayAlarm) {
        FtrSet(REPORT_CREATOR, 2, 1);
        UInt32 original = PrefGetPreference(prefAlarmSoundVolume);
        PrefSetPreference(prefAlarmSoundVolume, 32);
        UInt32 start = TimGetTicks();
        SndPlaySystemSound(sndAlarm);
        UInt32 elapsed = TimGetTicks() - start;
        PrefSetPreference(prefAlarmSoundVolume, original);
        FtrSet(REPORT_CREATOR, 4, original);
        FtrSet(REPORT_CREATOR, 5, PrefGetPreference(prefAlarmSoundVolume));
        FtrSet(REPORT_CREATOR, 3, elapsed);
        EventType wake;
        MemSet(&wake, sizeof(wake), 0);
        wake.eType = nilEvent;
        EvtAddEventToQueue(&wake);
        return errNone;
    }
    if (command != sysAppLaunchCmdNormalLaunch) return errNone;
    ProbeState state;
    MemSet(&state, sizeof(state), 0);
#ifdef PROBE_NATIVE_AUDIO
    MemMove(state.data, "CPA1", 4);
    Put32(state.data + 4, PROBE_NATIVE_AUDIO_NONCE);
    Err err = errNone;
#elif defined(PROBE_SD_ONLY)
    MemMove(state.data, "CPR1", 4);
    Err err = RunSdChecks();
    if (err != errNone) return err;
#else
    MemMove(state.data, "CPR1", 4);
    Err err = ExportWaveResources();
    if (err != errNone) return err;
    RunSoundChecks(&state);
    RunMidiChecks(&state);
    ScheduleAlarm(&state);
#endif
    err = WriteReport(&state);
    if (err != errNone) return err;

    FrmGotoForm(MainForm);
    EventType event;
    UInt16 menuError = errNone;
    do {
        EvtGetEvent(&event, evtWaitForever);
#ifdef PROBE_NATIVE_AUDIO
        if (event.eType == penUpEvent && event.screenY >= 40 && event.screenY < 125)
            PlayNativeWave(&state);
#else
        RecordScheduledAlarm(&state);
        RecordPenEvent(&state, &event);
#endif
        if (!SysHandleEvent(&event) && !MenuHandleEvent(0, &event, &menuError) &&
            !AppHandleEvent(&event))
            FrmDispatchEvent(&event);
    } while (event.eType != appStopEvent);
    FrmCloseAllForms();
    return errNone;
}
