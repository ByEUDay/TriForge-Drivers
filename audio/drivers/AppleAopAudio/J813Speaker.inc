// SPDX-License-Identifier: MIT
#include "J813Speaker.h"
// Caller holds DmaLock. No bus access under the spinlock.
static enum j813_action J813SpeakerAction(PNTASI_AOP_T8152_STATE s)
{
    ULONGLONG now=T8152Now100ns();
    struct j813_inputs x;
    (void)ntasi_sgv2_tick(&s->Sgv2,now);
    x.fault=s->Sgv2.hard_fault || s->Supervisor.tripped || s->NeedEmergencyCutoff;
    x.running=s->SpeakerRenderRunning && s->SvcSpkr.Running && s->ChSpkr.Active && !s->Suspended;
    x.feedback=s->ChSense.Active && s->AmpsSenseArmed && s->AmpsReady && s->AmpsSdzHigh;
    x.protected_path=s->SpeakerguardRequiredReg && T8152SpeakerOutputPermitted(s);
    x.lease=ntasi_sgv2_audible_permitted(&s->Sgv2,now);
    x.active=s->AmpsOutputActive;
    return j813_decide(x);
}
static VOID J813SpeakerPeriod(PNTASI_AOP_T8152_STATE s, PUCHAR dst)
{
    ULONG frames=0;
    const ULONG n=NTASI_T8152_SPKR_PERIOD_FRAMES;
    RtlZeroMemory(dst,s->ChSpkr.PeriodBytes);
    if (s->ChSpkr.PeriodBytes!=sizeof(s->A3Period) ||
        s->Prof.SpkrFrameBytes!=16 || !s->StreamHooks[NtasiT8152StreamSpkr] ||
        s->StreamHooks[NtasiT8152StreamSpkr]->SpkrSlots!=4 ||
        s->StreamHooks[NtasiT8152StreamSpkr]->Channels!=4) {
        s->SpeakerAuthDenied++;
        return;
    }
    frames=AppleAopT8152AcxFetchRenderLocked(s->StreamHooks[NtasiT8152StreamSpkr],
        (PUCHAR)s->A3Period,n,NtasiT8152StreamSpkr);
    if (frames<n) s->SpeakerUnderruns++;
    if (frames<=n && J813SpeakerAction(s)==J813_UPDATE) {
        RtlCopyMemory(dst,s->A3Period,(SIZE_T)frames*16u);
        s->SpeakerFramesWritten+=frames;
    } else if (s->SpeakerRenderRunning) s->SpeakerAuthDenied++;
    RtlZeroMemory(s->A3Period,sizeof(s->A3Period));
}
// CtrlLock held at PASSIVE_LEVEL. Recheck after the hardware ramp and I2C writes.
static NTSTATUS A3Silence(PNTASI_AOP_T8152_STATE s)
{
    NTSTATUS status=T8152AmpsEnterMuteWithSense(s);
    if (!NT_SUCCESS(status)) T8152EmergencyDropSdz(s,"A3 mute failed");
    return status;
}
static NTSTATUS T8152Sgv2SyncHardwareLocked(PNTASI_AOP_T8152_STATE s)
{
    enum j813_action a;
    NTSTATUS status;
    UCHAR dvc;
    if (!s || s->Prof.Board!=NtasiAopBoardJ813 || s->Suspended || !s->AmpsReady || !s->AmpsSdzHigh)
        return STATUS_SUCCESS;
    WdfSpinLockAcquire(s->DmaLock);
    a=J813SpeakerAction(s);
    dvc=ntasi_t8142_dvc_for_ceiling(s->Sgv2.granted_ceiling_cdb,s->EffectiveDvcFloor);
    WdfSpinLockRelease(s->DmaLock);
    if (a==J813_CUT) goto cutoff;
    if (a==J813_MUTE) return A3Silence(s);
    if (a==J813_WAIT || a==J813_STOP) return STATUS_SUCCESS;
    if (a==J813_ARM) {
        status=T8152AmpsEnterActive(s);
        if (status==STATUS_ACCESS_DENIED) return A3Silence(s);
        if (!NT_SUCCESS(status)) goto cutoff;
    } else {
        for (ULONG i=0;i<s->Prof.AmpCount;i++) {
            if (s->AmpDvcCurrent[i]==dvc) continue;
            status=T8152AmpWriteReg(s,s->Prof.Amps[i].i2c_addr,NTASI_TAS2764_REG_DVC,dvc);
            if (!NT_SUCCESS(status) || !NT_SUCCESS(T8152VerifyDvc(s,i,dvc))) goto cutoff;
            s->AmpDvcCurrent[i]=dvc;
        }
    }
    WdfSpinLockAcquire(s->DmaLock);
    a=J813SpeakerAction(s);
    WdfSpinLockRelease(s->DmaLock);
    if (a==J813_CUT) goto cutoff;
    return a==J813_UPDATE ? STATUS_SUCCESS : A3Silence(s);
cutoff:
    WdfSpinLockAcquire(s->DmaLock);
    ntasi_sgv2_on_hard_fault(&s->Sgv2);
    WdfSpinLockRelease(s->DmaLock);
    T8152EmergencyDropSdz(s,"A3 amplifier fault");
    return STATUS_DEVICE_HARDWARE_ERROR;
}
