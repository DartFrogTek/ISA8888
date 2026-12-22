# AI Disclosure
Yes, I have used and will continue to use AI on this project. That said, it really only started writing code with me late in the process.

I spent almost two years on this first: reading and posting on VOGONS, studying MindShare PCIe/PCI/ISA books and chip/motherboard datasheets, researching how ISA, PCI and DMA really work, designing and building the boards, and writing the first drivers and test code to get port I/O and DMA working on real cards. AI never wire wrapped the first prototype card I designed for me.

Early on, AI did help me find things online, fact check things and write documentation, but that was about it. I actually had to argue with Claude, ChatGPT and other models to convince them it was working, using oscilloscope screenshots, logic analyzer captures and the running code to prove the buses were doing what I said they were. AI was adamant I was wrong, and it took a lot of work to get it to understand what was really going on. Now that my work is public, an AI can look it up and gladly tell you how to do it.

There's very little out there about putting ISA cards behind a modern PCIe slot, and AI can't solder a board, probe a bus or tell you why a machine just locked up. That took a lot of dead ends, bench time and human stubbornness.

Once the hard parts were proven, I brought in AI to speed up development: driver and DOSBox-X code, test scripts, docs, board analysis and cleanup, and some layout revisions. I decide what gets built, and I test it on real hardware. If you want to call that AI slop, so be it, but it ignores the almost two years of human work underneath it.

---

The first ISA8888 prototype, designed and wired by hand. Taken mid-build after ISA side was completed.
![Hand wired prototype mid-build](hardware/old.jpg)

The first ISA8888 PCB prototype, designed and soldered by hand.
![Prototype PCB](hardware/proto_pcb.jpg)
