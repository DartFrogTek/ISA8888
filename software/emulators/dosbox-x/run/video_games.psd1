# Which video card each game wants, for  dev_vga.ps1 -Game <name>.
#
# Type  the card: vga, svga, ega, cga, hercules, mda, tandy, incolor, colorplus or pc1
# Run   DOS commands, from C: (software\testbed\hdd)
# Set   optional: DOSBox-X settings, "section name" = value
@{
    doom   = @{ Type = 'vga'; Run = @('cd \doom', 'doom') }
    duke3d = @{ Type = 'vga'; Run = @('cd \apps\duke3d\c\duke3d', 'duke3d') }

    # Yours, for example:
    # mygame = @{ Type = 'cga'; Run = @('cd \games\mygame', 'mygame'); Set = @{ 'cpu cycles' = 'fixed 300' } }
}
