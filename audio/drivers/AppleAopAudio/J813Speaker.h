// SPDX-License-Identifier: MIT
#pragma once
enum j813_action { J813_STOP, J813_WAIT, J813_ARM, J813_UPDATE, J813_MUTE, J813_CUT };
struct j813_inputs {
    unsigned fault, running, feedback, protected_path, lease, active;
};
static inline enum j813_action j813_decide(struct j813_inputs x)
{
    if (x.fault) return J813_CUT;
    if (!x.running || !x.feedback || !x.protected_path || !x.lease)
        return x.active ? J813_MUTE : (x.running ? J813_WAIT : J813_STOP);
    return x.active ? J813_UPDATE : J813_ARM;
}
// ACX interleaved PCM to the four low-24-bit TDM words, in APO lane order.
static inline void j813_pcm(const unsigned char *p, int32_t *out, size_t frames, unsigned bits)
{
    if (!p || !out || (bits!=16 && bits!=24 && bits!=32)) return;
    for (size_t f=0; f<frames; ++f) {
        for (unsigned ch=0; ch<4; ++ch, p+=bits/8) {
            const unsigned char *s=p+(bits==32);
            unsigned v=bits==16 ? ((unsigned)s[0]<<8)|((unsigned)s[1]<<16)
                                : s[0]|((unsigned)s[1]<<8)|((unsigned)s[2]<<16);
            *out++=(int32_t)(v^0x800000u)-0x800000;
        }
    }
}
