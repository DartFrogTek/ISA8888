# Disk profile: which hdd/ folders go where on the DOS drive.  mkdisk.ps1
# -Disk builds a raw HDD image with this layout (every name 8.3).
# Missing sources are skipped with a warning, so the image can be built with
# only the downloadable items.
@{
    Label  = 'ISA8888'
    SizeMB = 256
    Map    = @{
        'DOOM'    = 'doom'
        'ST3'     = 'apps/st3/c'
        '2NDREAL' = 'apps/secondreality/c'
        'DUKE3D'  = 'apps/duke3d/c/DUKE3D'
        'ROTT'    = 'apps/rott/c/ROTT'
        'NET'     = 'net'
    }
}
