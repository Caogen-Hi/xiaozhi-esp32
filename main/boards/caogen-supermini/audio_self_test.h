#pragma once

// Diagnostic build support. Creates temporary I2S channels and must run before
// the regular AudioCodec is created.
void RunCaogenAudioSelfTest();
