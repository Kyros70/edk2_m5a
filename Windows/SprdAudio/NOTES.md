# M5A audio: what is known (UMS9230 1H10, SC2730 codec)

Sources: kernel_modules/kernel5.4/audio_driver, Android playback dmesg (aud3), PMIC regmap dump (aud5), gpio debugfs.

## Playback path (speaker, 48 kHz stereo S16)
AP PCM buffer -> AP DMA ("fast_p" channel) -> MCDT -> AGDSP (runs l_agdsp) -> VBC DAC0 -> IIS0 -> SC2730 codec -> speaker amp.
ASoC scene is VBC_DAI_ID_FAST_P / BE_DAI_ID_FAST_P_CODEC (id 3), VBC data format L16, 2 channels.

## Speaker amp
GPIO 220 (AP GPIO chip 641b0000.gpio, base 64), hook_general_spk mode 1 on=1. Shows as "gpio-220 out hi" in debugfs gpio while playing.
NOT 156.

## AGDSP / SIPC
- Firmware l_agdsp loaded at 0x89000000, boot vector 0x2300 (SprdAgdspDxe does this, DSP runs).
- Shared message area 0x94380000 (size 0x4000). Layout: [tx ring][rx ring][16-byte header: txrd, txwr, rxrd, rxwr as u32].
  tx/rx ring size = (size - 16) / 2 each, messages are 16 bytes: u16 command, u16 channel, u32 p0..p3.
- Doorbell is the SPRD hardware mailbox: value = (command << 48) | (channel << 32) | parameter0.
- Channels: 0 VBC_CTL, 1 MP3, 2 DSP_ASSERT_CTL, 3 DSP_PCM, 4 DSP_LOG, 5 DSP_MEM, 15 MISC, ...
- Handshake: SMSG_CONNECT_MAGIC 0xBEEE / DISCONNECT 0xEDDD.

## Commands seen while starting playback (channel 0 unless noted)
- ch2 cmd 0x34 p0=5 p1=8 (audio pipe user message, sent on first access)
- cmd 0x9 p0=<id> p1=0xffffffff p2=0x94380000 (set VBC parameter; DSP answers with same cmd). ids seen: 0x15, 0x17, 0x1d, 0x1e, 0x3
  0x1d / 0x1e = IIS TX width / L-R mode (24 bit, RIGHT_HIGH), 0x15 = IIS TX mux (DAC0/DAC1 -> IIS0)
- cmd 0xb p0=0x474b0000 (profile apply, "dsp_vbc" profile, mode offset 71)
- cmd 0x4, 0x6, 0x7 p0=3 (scene startup / hw_params / trigger for scene 3)
- AP wakes the DSP first: agdsp_access_enable, ap_access_ena_reg = 0x20.

## SC2730 codec registers during playback (regmap spi4.0, 4-byte stride, 0x1800..0x1c2c)
1800=b000 1804=2730 1808=63be 180c=2e3 1810=c8cf 1838=8000 183c=10 1840=2cf 1844=fb29 1848=8000 184c=10 1850=2cf 1854=fb1a
1858=8000 1860=2c8 1864=faf0 1868=8000 186c=10 1870=d8f 1874=fae0 1878=8000 187c=10 1880=948 1884=b0 1888=8000 1890=948 1894=c0
1898=8000 189c=10 18a0=c8 18a4=c6 18a8=8000 18ac=10 18b0=c8 18b4=d0 18b8=c004 18bc=3f98 18c0=10 18c4=548 18c8=cf1 18d0=8000
18d8=2c8 18dc=110 18e8=c0 18ec=800 1a28=810a 1a44=98a 1a48=5 1a4c=716 1a50=6000 1a54=20 1a58=3ff 1a5c=4a00 1a60=102 1a68=c0
1a70=b0 1a80=e0 1a88=e0 1a8c=b000 1a90=b020 1a98=b004 1a9c=b020 1aa0=b02c 1aac=1000 1ac8=1024 1acc=4 1ad4=d034 1aec=1ce
1af0=20c 1af4=280 1af8=8000 1afc=be87 1b00=12 1b04=12 1b10=1 1b14=57 1b18=5 1b1c=750 1b20=896 1b24=47e 1b34=f8 1b38=600
1b3c=42 1b58=11 1b5c=1f 1b68=a030 1b70=2cfb 1b74=2cfb 1b78=3f32 1b80=4 1b84=102 1b88=800 1b8c=da42 1b90=70b4 1b94=a
1b98=1 1b9c=2 1ba0=400 1ba4=200 1ba8=1110 1bac=f0 1bb8=2 1bc0=195 1bc8=1 1bd0=8000 1bd4=8000 1bd8=8000 1bdc=1935
1be0=4001 1bec=a596 1bf0=90 1bf4=73b 1bf8=10 1bfc=1 1c04=1 1c08=53c2 1c0c=5eb 1c10=5ac6 1c28=100 1c2c=20

## Crashes when reading debugfs regmap
dummy-syscon@645b0000 resets the phone. Other 0x64xxxxxx syscons and spi4.0 are safe.

## Still needed for a Windows driver
AP DMA channel + slave id for "fast_p", MCDT register base and channel setup, mailbox base/doorbell register,
AGCP/VBC state (0x56xxxxxx, 0x51xxxxxx), and the VBC profile blob the DSP loads on cmd 0xb.
