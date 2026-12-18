# Testbed catalog: every third-party item the tests use.
#
# Kind = 'download'  fetch.ps1 downloads Url into cache/, checks Sha256 (when
#                    pinned), unpacks it into hdd/<Unpack>.  Only items that are
#                    clearly free to redistribute are downloads.
# Kind = 'byo'       bring your own: put the files in byo/<Id>/ (any layout),
#                    fetch.ps1 finds them, checks them and copies them into place.
#
# Files: hashes checked after unpacking (path relative to Unpack).
# RootFile: the file that tells fetch.ps1 where the program's root folder is
# inside an archive or a byo folder.
# Sha256 = '' means not pinned yet: fetch.ps1 prints the hash to pin.
# Files already in hdd/ (our tracked configs) are never overwritten.
@{
    Items = @(
        @{
            Id      = 'doom-sw'
            Name    = 'DOOM shareware v1.9 (id Software, 1995)'
            License = 'Shareware: the shareware episode may be copied and shared unmodified.'
            Kind    = 'download'
            Url     = 'https://archive.org/download/DoomsharewareEpisode/DoomV1.9sw1995idSoftwareInc.action.zip'
            Sha256  = '63ad7609f2e951fb2198f682e1226f003946c75c00b9785fa967ffb12c6745f7'
            Unpack  = 'doom'
            RootFile = 'DOOM1.WAD'
            Files   = @{
                'DOOM1.WAD' = '1d7d43be501e67d927e415e0b8f3e29c3bf33075e859721816f652a526cac771'
                'DOOM.EXE'  = 'b8020523561a5ad9706e009a52d61c578f37faafd85ac471962308406292ce27'
            }
        }
        @{
            Id      = 'secondreality'
            Name    = 'Second Reality (Future Crew, 1993)'
            License = 'Freeware: README.1ST allows free distribution without modification.'
            Kind    = 'download'
            Url     = 'https://files.scene.org/get/parties/1993/assembly93/demo/2nd_real.zip'
            Sha256  = '9dfdb9c312d736003cc363b151b6f366c481b3bd3bb78233cfff72ae677c5c95'
            Unpack  = 'apps/secondreality/c'
            RootFile = 'SECOND.EXE'
            Files   = @{
                'SECOND.EXE' = 'a0b637b1c6729aeee8874cb7de701f608fe6ec3028fd72652a962a3a2bd25d8f'
                'REALITY.FC' = 'cffb5839d0660f646c2474ff46452543997c3fc9469fa64401556c2d271aa63b'
            }
        }
        @{
            Id      = 'st3'
            Name    = 'Scream Tracker 3.21 (Future Crew, 1994)'
            License = 'Freeware: ST3.DOC section 1.3 allows free distribution.'
            Kind    = 'download'
            Url     = 'https://files.scene.org/get/resources/music/trackers/scrmt321.zip'
            Sha256  = 'b24a25faff9ee424e95b8f3da5c3ed25cca37cca5fb6e81b8f61f30c29c49c6e'
            Unpack  = 'apps/st3/c'
            RootFile = 'ST3.EXE'
            Files   = @{
                'ST3.EXE'    = 'ad8af2db8a57650c149fcabdb2fa5ae525891df62f911f97d15e5a4ae17826f6'
                'ARMANI.S3M' = '423bf2535e6e3ed8145279616e92de2bc82711619e2d139a238e16ca7026c399'
            }
        }
        @{
            Id      = 'duke3d-sw'
            Name    = 'Duke Nukem 3D shareware v1.3d (3D Realms, 1996)'
            License = 'Shareware with an installer: install it, then copy the DUKE3D folder to byo/duke3d-sw/.'
            Kind    = 'byo'
            Unpack  = 'apps/duke3d/c/DUKE3D'
            RootFile = 'DUKE3D.GRP'
            Files   = @{
                'DUKE3D.GRP' = 'f943d0c2e2a0803a644a2107c81ea897dec87596d9dd1a6a432131ad6f5818d6'
                'DUKE3D.EXE' = '6e6f5159f21e795302221622df8be89325ede968c099126d5421dbec589ab3be'
            }
        }
        @{
            Id      = 'rott-sw'
            Name    = 'Rise of the Triad: The HUNT Begins, shareware v1.3 (Apogee, 1995)'
            License = 'Shareware with an installer: install it, then copy the ROTT folder to byo/rott-sw/.'
            Kind    = 'byo'
            Unpack  = 'apps/rott/c/ROTT'
            RootFile = 'HUNTBGIN.WAD'
            Files   = @{
                'HUNTBGIN.WAD' = '863212c2c9af490271f32487e333c44de71f4f368d93e887181d4f7d9525e893'
                'ROTT.EXE'     = '2deedf54c45178792483114c017223407e3044abcc0863526aa477654a78569a'
            }
        }
        @{
            Id      = 'ultrasnd'
            Name    = 'Gravis UltraSound drivers and MIDI patches v4.11 (ULTRASND folder)'
            License = 'Not redistributable: copy your own ULTRASND folder (with MIDI\*.PAT) to byo/ultrasnd/.'
            Kind    = 'byo'
            Unpack  = 'doom/ULTRASND'
            RootFile = 'ULTRAMID.EXE'
            Files   = @{
                'ULTRAMID.EXE'     = 'e9f631450b9cc6954693be7c9ed1ae23b7428bb721f9c87c5c3ea320cb032b9e'
                'MIDI/ACPIANO.PAT' = 'a138ca87e6cd82833edb84726b71fab6c684448e4df1f04678db443830c184e1'
            }
        }
        @{
            Id      = 'mtcp'
            Name    = 'mTCP (Michael Brutman) and the Crynwr NE2000 packet driver (pktd11.zip)'
            License = 'mTCP is GPL v3 and the Crynwr packet drivers are GPL; not pinned here yet. Copy DHCP.EXE, PING.EXE and NE2000.COM to byo/mtcp/.'
            Kind    = 'byo'
            Unpack  = 'net'
            RootFile = 'DHCP.EXE'
            Files   = @{
                'DHCP.EXE'   = ''
                'NE2000.COM' = ''
            }
        }
    )
}
