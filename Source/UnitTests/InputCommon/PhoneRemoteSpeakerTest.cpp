// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "AudioCommon/Mixer.h"
#include "Common/CommonTypes.h"

namespace
{
struct Taken
{
  std::size_t index = 0;
  u32 sample_rate = 0;
  u8 volume = 0;
  std::vector<s16> samples;
};
}  // namespace

// The mixer offers each Wii Remote's speaker audio to the installed sink (the phones) with the
// remote's number, the sample rate in Hz and the volume the game set.
TEST(PhoneRemoteSpeaker, MixerOffersWiimoteAudioToTheSink)
{
  std::vector<Taken> taken;
  bool take = true;
  Mixer::SetWiimoteSpeakerSink(
      [&](std::size_t index, std::span<const s16> samples, u32 sample_rate, u8 volume) {
        taken.push_back({index, sample_rate, volume, {samples.begin(), samples.end()}});
        return take;
      });

  Mixer mixer(48000);
  const std::array<s16, 4> samples{10, -20, 30, -40};
  mixer.SetWiimoteSpeakerVolume(1, 100, 200);
  mixer.PushWiimoteSpeakerSamples(1, samples.data(), samples.size(),
                                  Mixer::FIXED_SAMPLE_RATE_DIVIDEND / 6000);

  ASSERT_EQ(taken.size(), 1u);
  EXPECT_EQ(taken[0].index, 1u);
  EXPECT_EQ(taken[0].sample_rate, 6000u);
  EXPECT_EQ(taken[0].volume, 200);
  EXPECT_EQ(taken[0].samples, (std::vector<s16>{10, -20, 30, -40}));

  // A sink that declines (no phone in that slot) leaves the audio to the computer.
  take = false;
  mixer.PushWiimoteSpeakerSamples(2, samples.data(), samples.size(),
                                  Mixer::FIXED_SAMPLE_RATE_DIVIDEND / 3000);
  ASSERT_EQ(taken.size(), 2u);
  EXPECT_EQ(taken[1].index, 2u);
  EXPECT_EQ(taken[1].sample_rate, 3000u);

  Mixer::SetWiimoteSpeakerSink(nullptr);
  mixer.PushWiimoteSpeakerSamples(1, samples.data(), samples.size(),
                                  Mixer::FIXED_SAMPLE_RATE_DIVIDEND / 6000);
  EXPECT_EQ(taken.size(), 2u);
}
