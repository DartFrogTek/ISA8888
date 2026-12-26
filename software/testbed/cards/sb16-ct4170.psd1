# Card profile (2026-12-26): a Creative Sound Blaster 16 CT4170 (Vibra16XV, Plug and Play)
# behind the IT8888.
# Passed on the M93p behind the ASM1083 on 2026-12-26 for the Tested lists below; the
# report shows HOLD for anything else.
# No jumpers: `it8888ctl setup` finds the card with the ISA Plug and Play protocol and gives
# it 220h, 330h and 388h, IRQ 5 and DMA 1, after each power-on (core isa8888_pnp.c).  The
# slot has 8-bit DMA, so no 16-bit channel: 16-bit sound goes over DMA 1 too (BLASTER H1).
# Next to a GUS it gets IRQ 7 and DMA 3; AsksSetup makes dev_sb.ps1 take over what the
# setup says.
@{
    Name        = 'sb16-ct4170'
    Description = 'Creative Sound Blaster 16 CT4170 (Plug and Play) at 220h, IRQ 5, DMA 1 (16-bit data over the same 8-bit DMA 1), OPL3 at its base+0..3'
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
    # as the CT2230, where it sounded right in Doom; here Doom's music is still low under its effects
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
        Dsp            = '4.16'
        Pcm            = '8/16-bit mono and stereo'
        MaxRateNormal  = 44100
        HighSpeed      = 'not looked at on this card'
        Opl            = "Creative's own copy of the OPL3 (CQM)"
        Mixer          = 'CT1745 type: 82h IRQ status (bit 0 8-bit, bit 1 16-bit)'
        Speaker        = 'not looked at on this card'
    }
    # 2026-12-26: sb-step-test 7 sb16=1 (C6h, DAh), 10 s over DMA 3, 107 card IRQs, none late;
    # Doom with -CardOpl (41h, C6h, E1h, F2h; 22050 bytes a second), 2950 card IRQs
    TestedDsp   = @('41','C6','D1','D3','DA','E1','F2')
    TestedRates = @(22050)              # bytes a second
    TestedModes = @('sb16-8bit')        # sb16=2 (B6h, 16-bit) not run yet
    TestedExits = @('card idle')
}
