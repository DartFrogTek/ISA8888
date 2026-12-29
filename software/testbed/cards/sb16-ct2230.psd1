# Card profile (2026-12-26): a Creative Sound Blaster 16 CT2230 behind the IT8888.
# Passed on the M93p behind the ASM1083 on 2026-12-26 for the Tested lists below; the
# report shows HOLD for anything else.
# Jumpers for this profile, all closed as from the factory: IOS0 and IOS1 (220h),
# MSEL and MPUEN (MIDI at 330h), JYEN (joystick).  The card has no jumpers for IRQ and
# DMA: it8888ctl setup writes IRQ 5 and DMA 1 to its mixer (80h, 81h) after each power-on
# (core isa8888_sb16_config) and leaves the 16-bit channel out, so 16-bit sound goes over
# DMA 1 too (BLASTER H1), unless dev_sb.ps1 has -Dma16 (DMA 5, H5).  Next to a PicoGUS in GUS mode, which has IRQ 5 and DMA 1, the
# setup gives it IRQ 7 and DMA 3; AsksSetup makes dev_sb.ps1 take over what the setup says.
@{
    Name        = 'sb16-ct2230'
    Description = 'Creative Sound Blaster 16 CT2230 at 220h, IRQ 5, DMA 1 (16-bit data over the same 8-bit DMA 1), OPL3 at its base+0..3'
    SbType      = 6
    Draft       = $false
    Kind        = 'sb'                  # the sound device a program is told about: sb (with adlib)
    Devices     = @('sb', 'adlib')      # program device entries this card can serve
    Base        = '220'
    Irq         = 5
    Dma         = 1
    Ports       = '220-22f,388-38b:8220'  # guest ports -> real ports (OPL 388h-38Bh to the card's base+0..3)
    Blaster     = 'A220 I5 D1 H1 T6'
    AsksSetup   = $true                 # Irq, Dma and Blaster: from `it8888ctl setup` when a run starts
    Ultrasnd    = ''
    # DOSBox-X [isa8888] options for a card run ("isa8888 <key>=<value>"), as for the PicoGUS
    Bridge      = @{
        'sb ring'                             = 'true'
        'sb irq from card'                    = 'true'
        'sb lag us'                           = '0'
        'sb opl read after write'             = 'true'
        'sb read after write during transfer' = 'true'
    }
    # 2026-12-26: at the card's own FM level (26h = CCh) Doom's music was lost under its effects;
    # at FFh both sounded right.  Written once at the start with -CardOpl.
    Levels      = @{ MixerFm = 255 }
    # DOSBox-X's own devices that must stay off this card's ports
    Dosbox      = @{
        'sblaster sbtype'   = 'none'
        'sblaster sbbase'   = '2a0'
        'sblaster oplmode'  = 'none'
        'mixer nosound'     = 'true'
        'speaker pcspeaker' = 'false'
    }
    SetupScript = 'dev_sb_setup.ps1'
    SetupMarker = 'sb'
    CardRunner  = 'dev_sb.ps1'
    SimRunner   = '..\sim\simrun.ps1'
    Caps        = @{
        Dsp            = '4.11'
        Pcm            = '8/16-bit mono and stereo'
        MaxRateNormal  = 44100
        HighSpeed      = 'not looked at on this card'
        Opl            = 'OPL3 inside the CT1747'
        Mixer          = 'CT1745: 80h/81h IRQ/DMA select, 82h IRQ status (bit 0 8-bit, bit 1 16-bit)'
        Speaker        = 'not looked at on this card'
    }
    # 2026-12-26: sb-step-test 7 sb16=1 (C6h, DAh) and sb16=2 (B6h, D9h), 10 s each, no
    # late card IRQ; Doom with -CardOpl (41h, C6h, E1h, F2h; 22050 bytes a second)
    # 2026-12-29: Duke3D, dev_sb.ps1 -Stereo -Dma16: 16-bit stereo at 11000 Hz over DMA 5 (42h, D0h, D5h new)
    TestedDsp   = @('41','42','B6','C6','D0','D1','D3','D5','D9','DA','E1','F2')
    TestedRates = @(22050, 44000, 44100)       # bytes a second: 44100 is 16-bit mono at 22050 Hz
    TestedModes = @('sb16-8bit','sb16-16bit')   # mono by the tool, 8-bit stereo by Doom
    TestedExits = @('card idle')
}
