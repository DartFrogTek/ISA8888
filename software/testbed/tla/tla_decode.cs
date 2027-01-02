// tla_decode.cs: reads the two TLA714 exports of one capture (ISA probe card on LA 1,
// PCI probe card on LA 2) and turns the samples into bus cycles (2027-01-01).
// Compiled by tla_check.ps1 with Add-Type; C# 5, for Windows PowerShell 5.1.
//
// Columns are counted from the right, because the TLA puts its own default groups
// in front.  Groups and bit order are those of tla_setup_standard.vbs.
using System;
using System.Collections.Generic;
using System.IO;
using System.Globalization;

namespace Isa8888Tla
{
    public class IsaCycle
    {
        public string Kind;        // IOR IOW MEMR MEMW
        public string Class;       // PIO DMA REFRESH
        public double T;           // ns, strobe falls
        public double Width;       // ns
        public int SA;             // in the middle of the strobe
        public int LA;             // LA23-LA17
        public int SD;             // one sample before the strobe ends
        public bool Sbhe;          // asserted
        public int Dack;           // channel, -1 = none
        public int DackCount;      // how many DACK# are low
        public bool Smem;          // SMEMR#/SMEMW# went low with it
        public bool Cs16;          // IOCS16# or MEMCS16# in the middle
        public double Wait;        // ns that IOCHRDY was low inside the strobe
        public bool Tc;            // TC high inside the strobe
        public double Setup;       // ns the address was stable before the strobe, -1 = longer than looked at
        public double Access;      // reads: ns from the strobe to the last change of the used data lines
        public int AddrChanged;    // samples inside the strobe with another address
    }
    public class PciCycle
    {
        public double T, End;      // ns: address phase, last clock
        public int Cmd;
        public uint Addr, Data;
        public int Be;             // as on the bus, 0 = byte used
        public int Devsel;         // 1 fast, 2 medium, 3 slow, 4 subtractive, 0 = nobody
        public bool Done;          // data moved (TRDY#)
        public bool Retry;         // STOP# without data
        public bool ByIt8888;      // GNT# was low on the clock before: the IT8888 is the master
        public int ParityBad;      // 1 address, 2 data, 3 both
        public int Tries;          // of a merged request: attempts
        public double First;       // of a merged request: its first attempt
    }
    public class Edge { public double T; public string Name; public int Level; }

    public class Isa
    {
        public double[] T; public int[] SA, LA, SD, Ctl, Drq, Dack, Irq, Clk;
        public List<IsaCycle> Cycles = new List<IsaCycle>();
        public List<Edge> Edges = new List<Edge>();          // IRQ, DRQ, DACK, TC, RESETDRV, IOCHCK#, MASTER#
        public List<string> Glitches = new List<string>();   // strobes under 20 ns
        public List<double> DackWidths = new List<double>();
        public double Step, Bclk; public bool Osc;
        public int OverlapSamples, TwoDackSamples;
        static readonly string[] CtlName = { "RESETDRV", "IOCHCK#", "MASTER#", "IOCS16#", "MEMCS16#", "0WS#", "REFRESH#", "SBHE#", "AEN", "BALE", "IOCHRDY", "IOW#", "IOR#", "MEMW#", "MEMR#", "SMEMW#", "SMEMR#" };
        static readonly string[] IrqName = { "IRQ3", "IRQ4", "IRQ5", "IRQ6", "IRQ7", "IRQ9", "IRQ10", "IRQ11", "IRQ12", "IRQ14", "IRQ15" };
        static readonly string[] DrqName = { "TC", "DRQ0", "DRQ1", "DRQ2", "DRQ3", "DRQ5", "DRQ6", "DRQ7" };
        static readonly int[] DackCh = { 0, 1, 2, 3, 5, 6, 7 };

        public static Isa Load(string path)
        {
            List<string[]> r = Csv.Read(path, 9);
            Isa c = new Isa(); int n = r.Count;
            c.T = new double[n]; c.SA = new int[n]; c.LA = new int[n]; c.SD = new int[n]; c.Ctl = new int[n];
            c.Drq = new int[n]; c.Dack = new int[n]; c.Irq = new int[n]; c.Clk = new int[n];
            for (int i = 0; i < n; i++)
            {
                string[] f = r[i]; int k = f.Length;
                c.T[i] = Csv.Ns(f[k - 1]); c.Clk[i] = Csv.Hex(f[k - 2]); c.Irq[i] = Csv.Hex(f[k - 3]); c.Dack[i] = Csv.Hex(f[k - 4]);
                c.Drq[i] = Csv.Hex(f[k - 5]); c.Ctl[i] = Csv.Hex(f[k - 6]); c.SD[i] = Csv.Hex(f[k - 7]); c.LA[i] = Csv.Hex(f[k - 8]); c.SA[i] = Csv.Hex(f[k - 9]);
            }
            c.Decode();
            return c;
        }
        int Bit(int i, int b) { return (Ctl[i] >> b) & 1; }

        void Decode()
        {
            int n = T.Length;
            Step = (T[n - 1] - T[0]) / (n - 1);
            Bclk = Csv.Period(Clk, 1, T);
            // the crystal: 14.318 MHz is about half high and changes every 35 ns
            int osc = 0; for (int i = 1; i < n; i++) if (((Clk[i] ^ Clk[i - 1]) & 1) != 0) osc++;
            Osc = osc * 1000.0 / (T[n - 1] - T[0]) > 20;
            Strobe("IOR", 12, -1, 3); Strobe("IOW", 11, -1, 3); Strobe("MEMR", 14, 16, 4); Strobe("MEMW", 13, 15, 4);
            Cycles.Sort(delegate (IsaCycle a, IsaCycle b) { return a.T.CompareTo(b.T); });
            for (int i = 0; i < n; i++)
            {
                if (DackLow(i) > 1) TwoDackSamples++;
                // both directions on the same side at once is never right
                if ((Bit(i, 12) == 0 && Bit(i, 11) == 0) || (Bit(i, 14) == 0 && Bit(i, 13) == 0)) OverlapSamples++;
            }
            Lines(Irq, IrqName); Lines(Drq, DrqName);
            for (int b = 0; b < 7; b++) Line(Dack, b, "DACK" + DackCh[b] + "#");
            Line(Ctl, 0, "RESETDRV"); Line(Ctl, 1, "IOCHCK#"); Line(Ctl, 2, "MASTER#"); Line(Ctl, 10, "IOCHRDY");
            Edges.Sort(delegate (Edge a, Edge b) { return a.T.CompareTo(b.T); });
            int down = -1;
            for (int i = 1; i < n; i++)
            {
                if (DackLow(i - 1) == 0 && DackLow(i) > 0) down = i;
                if (DackLow(i - 1) > 0 && DackLow(i) == 0 && down >= 0) DackWidths.Add(T[i] - T[down]);
            }
        }
        int DackLow(int i) { int k = 0; for (int b = 0; b < 7; b++) if (((Dack[i] >> b) & 1) == 0) k++; return k; }
        void Lines(int[] v, string[] names) { for (int b = 0; b < names.Length; b++) Line(v, b, names[b]); }
        // edges that hold for 20 ns
        void Line(int[] v, int b, string name)
        {
            int n = v.Length, hold = Math.Max(1, (int)Math.Round(20 / Step)), cur = (v[0] >> b) & 1;
            for (int i = 1; i < n - hold; i++)
            {
                int x = (v[i] >> b) & 1; if (x == cur) continue;
                bool ok = true; for (int j = 1; j < hold; j++) if (((v[i + j] >> b) & 1) != x) { ok = false; break; }
                if (ok) { Edge e = new Edge(); e.T = T[i]; e.Name = name; e.Level = x; Edges.Add(e); cur = x; }
            }
        }
        void Strobe(string kind, int bit, int small, int cs16)
        {
            int n = T.Length, i = 1;
            while (i < n)
            {
                if (!(Bit(i, bit) == 0 && Bit(i - 1, bit) == 1)) { i++; continue; }
                int a = i; while (i < n && Bit(i, bit) == 0) i++;
                if (i >= n) break;                      // not finished in this capture
                double w = T[i] - T[a];
                if (w < 20) { Glitches.Add(kind + "# low for " + w.ToString("0", CultureInfo.InvariantCulture) + " ns at " + T[a].ToString("0", CultureInfo.InvariantCulture)); continue; }
                int m = (a + i) / 2, e = i - 1;
                IsaCycle c = new IsaCycle();
                c.Kind = kind; c.T = T[a]; c.Width = w; c.SA = SA[m]; c.LA = LA[m]; c.SD = SD[e]; c.Sbhe = Bit(m, 7) == 0;
                c.DackCount = DackLow(m); c.Dack = -1;
                for (int b = 0; b < 7; b++) if (((Dack[m] >> b) & 1) == 0) { c.Dack = DackCh[b]; break; }
                c.Class = Bit(m, 6) == 0 ? "REFRESH" : (Bit(m, 8) == 1 || c.Dack >= 0) ? "DMA" : "PIO";
                c.Smem = small >= 0 && Bit(m, small) == 0;
                c.Cs16 = Bit(m, cs16) == 0;
                for (int j = a; j < i; j++) { if (Bit(j, 10) == 0) c.Wait += Step; if ((Drq[j] & 1) == 1) c.Tc = true; }
                // the first and the last 20 ns may show crosstalk of the data lines
                int skip = (int)Math.Round(20 / Step);
                for (int j = a + skip; j < i - skip; j++) if (SA[j] != c.SA) c.AddrChanged++;
                int s = a; while (s > 0 && SA[s - 1] == c.SA && a - s < 400) s--;
                c.Setup = (s == 0 || a - s >= 400) ? -1 : T[a] - T[s];
                int mask = Used(c); int q = e; while (q > a && ((SD[q - 1] ^ c.SD) & mask) == 0) q--;
                c.Access = T[q] - T[a];
                Cycles.Add(c);
            }
        }
        // the data lines this cycle uses
        public static int Used(IsaCycle c)
        {
            if (c.Class == "DMA") return c.Dack >= 5 ? 0xFFFF : 0xFF;
            if (!c.Cs16) return 0xFF;
            return ((c.SA & 1) == 0 ? 0xFF : 0) | (c.Sbhe ? 0xFF00 : 0);
        }
        public double Low(string name) { int b = Array.IndexOf(CtlName, name); int k = 0; for (int i = 0; i < T.Length; i++) if (Bit(i, b) == 0) k++; return 100.0 * k / T.Length; }
    }

    public class Pci
    {
        public double[] T; public uint[] AD; public int[] Cbe, Ctl, Arb, Int, Clk;
        public List<PciCycle> Cycles = new List<PciCycle>();
        public double Clock; public int PerrClocks, SerrClocks, RstSamples;
        public int[] IntLow = new int[5];     // samples low: INTA# INTB# INTC# INTD# PME#
        // Ctl: FRAME# IRDY# TRDY# DEVSEL# STOP# LOCK# PERR# SERR# PAR from bit 8 down.  Arb: REQ# GNT# RST# IDSEL from bit 3 down
        public static Pci Load(string path)
        {
            List<string[]> r = Csv.Read(path, 7);
            Pci c = new Pci(); int n = r.Count;
            c.T = new double[n]; c.AD = new uint[n]; c.Cbe = new int[n]; c.Ctl = new int[n]; c.Arb = new int[n]; c.Int = new int[n]; c.Clk = new int[n];
            for (int i = 0; i < n; i++)
            {
                string[] f = r[i]; int k = f.Length;
                c.T[i] = Csv.Ns(f[k - 1]); c.Clk[i] = Csv.Hex(f[k - 2]); c.Int[i] = Csv.Hex(f[k - 3]); c.Arb[i] = Csv.Hex(f[k - 4]);
                c.Ctl[i] = Csv.Hex(f[k - 5]); c.Cbe[i] = Csv.Hex(f[k - 6]); c.AD[i] = uint.Parse(f[k - 7], NumberStyles.HexNumber, CultureInfo.InvariantCulture);
            }
            c.Decode();
            return c;
        }
        static int Ones(uint v) { int k = 0; while (v != 0) { k += (int)(v & 1); v >>= 1; } return k; }

        void Decode()
        {
            int n = T.Length;
            Clock = Csv.Period(Clk, 0, T);
            for (int i = 0; i < n; i++) { for (int b = 0; b < 5; b++) if (((Int[i] >> (4 - b)) & 1) == 0) IntLow[b]++; if (((Arb[i] >> 1) & 1) == 0) RstSamples++; }
            // what the bus had just before each rising clock edge
            List<int> ck = new List<int>();
            for (int i = 1; i < n; i++) if ((Clk[i] & 1) == 1 && (Clk[i - 1] & 1) == 0) ck.Add(i - 1);
            PciCycle c = null; int frameWas = 0, clocks = 0;
            for (int q = 0; q < ck.Count; q++)
            {
                int i = ck[q], x = Ctl[i];
                int frame = (x >> 8) & 1, irdy = (x >> 7) & 1, trdy = (x >> 6) & 1, dev = (x >> 5) & 1, stop = (x >> 4) & 1;
                if (((x >> 2) & 1) == 0) PerrClocks++;
                if (((x >> 1) & 1) == 0) SerrClocks++;
                if (c == null)
                {
                    if (frame == 0 && frameWas == 1)
                    {
                        c = new PciCycle(); c.T = T[i]; c.First = c.T; c.Tries = 1; c.Cmd = Cbe[i] & 15; c.Addr = AD[i]; clocks = 0;
                        c.ByIt8888 = q > 0 && ((Arb[ck[q - 1]] >> 2) & 1) == 0;
                        if (q + 1 < ck.Count && ((Ones(AD[i]) + Ones((uint)c.Cmd) + (Ctl[ck[q + 1]] & 1)) & 1) != 0) c.ParityBad |= 1;
                    }
                }
                else
                {
                    clocks++;
                    if (dev == 0 && c.Devsel == 0) c.Devsel = Math.Min(clocks, 4);
                    if (irdy == 0 && trdy == 0 && !c.Done)       // single data phase: the first is kept
                    {
                        c.Done = true; c.Data = AD[i]; c.Be = Cbe[i] & 15;
                        if (q + 1 < ck.Count && ((Ones(AD[i]) + Ones((uint)c.Be) + (Ctl[ck[q + 1]] & 1)) & 1) != 0) c.ParityBad |= 2;
                    }
                    else if (irdy == 0 && stop == 0 && !c.Done) { c.Retry = true; c.Be = Cbe[i] & 15; }
                    else if (!c.Done && !c.Retry && irdy == 0) c.Be = Cbe[i] & 15;
                    if (frame == 1 && irdy == 1) { c.End = T[i]; Cycles.Add(c); c = null; }
                }
                frameWas = frame;
            }
        }
        // a retried cycle and its repeats as one request
        public List<PciCycle> Requests()
        {
            List<PciCycle> o = new List<PciCycle>();
            List<PciCycle> open = new List<PciCycle>();
            foreach (PciCycle c in Cycles)
            {
                PciCycle hit = null;
                foreach (PciCycle p in open) if (p.Cmd == c.Cmd && p.Addr == c.Addr && p.Be == c.Be && p.ByIt8888 == c.ByIt8888) { hit = p; break; }
                if (hit != null)
                {
                    hit.Tries++; hit.End = c.End; hit.ParityBad |= c.ParityBad;
                    if (c.Done) { hit.Done = true; hit.Data = c.Data; open.Remove(hit); }
                    continue;
                }
                PciCycle r = (PciCycle)Copy(c); o.Add(r);
                if (c.Retry && !c.Done) open.Add(r);
            }
            return o;
        }
        static PciCycle Copy(PciCycle c)
        {
            PciCycle r = new PciCycle(); r.T = c.T; r.End = c.End; r.Cmd = c.Cmd; r.Addr = c.Addr; r.Data = c.Data; r.Be = c.Be; r.Devsel = c.Devsel;
            r.Done = c.Done; r.Retry = c.Retry; r.ByIt8888 = c.ByIt8888; r.ParityBad = c.ParityBad; r.Tries = c.Tries; r.First = c.First; return r;
        }
        public static string Name(int cmd)
        {
            switch (cmd) { case 2: return "IO read"; case 3: return "IO write"; case 6: case 12: case 14: return "memory read"; case 7: case 15: return "memory write"; case 10: return "config read"; case 11: return "config write"; default: return "command " + cmd.ToString("X"); }
        }
    }

    public class Match { public IsaCycle I; public PciCycle P; public bool DataOk; public string Why = ""; }

    public static class Pair
    {
        static string Want(int cmd) { switch (cmd) { case 2: return "IOR"; case 3: return "IOW"; case 6: case 12: case 14: return "MEMR"; case 7: case 15: return "MEMW"; default: return ""; } }

        // each ISA cycle a PCI request asked for, and the byte(s) on both sides
        public static List<Match> Pio(Isa isa, List<PciCycle> req)
        {
            List<Match> o = new List<Match>();
            foreach (IsaCycle c in isa.Cycles)
            {
                if (c.Class != "PIO") continue;
                Match m = new Match(); m.I = c; o.Add(m);
                foreach (PciCycle p in req)
                {
                    if (p.ByIt8888 || Want(p.Cmd) != c.Kind || p.First > c.T + 60 || p.End < c.T) continue;
                    uint at = c.Kind[0] == 'I' ? (uint)(c.SA & 0xFFFF) : (uint)(c.SA | ((c.LA >> 3) << 20));
                    uint mask = c.Kind[0] == 'I' ? 0xFFFCu : 0xFFFFFCu;
                    if ((p.Addr & mask) != (at & mask) || ((p.Be >> (int)(at & 3)) & 1) != 0) continue;
                    m.P = p; break;
                }
                if (m.P == null) { m.Why = "no PCI cycle for it"; continue; }
                if (!m.P.Done) { m.Why = "the PCI side never took the data"; continue; }
                int lane = c.SA & 3, used = Isa.Used(c); m.DataOk = true;
                // an 8-bit card: one byte on SD0-7.  A 16-bit one: SD0-7 is the even byte, SD8-15 the odd one
                if (used == 0xFF) Byte(m, lane, c.SD & 0xFF);
                else { if ((used & 0xFF) != 0) Byte(m, lane & 2, c.SD & 0xFF); if ((used & 0xFF00) != 0) Byte(m, lane | 1, (c.SD >> 8) & 0xFF); }
            }
            return o;
        }
        static void Byte(Match m, int lane, int isa)
        {
            if (((m.P.Be >> lane) & 1) != 0) return;
            int pci = (int)((m.P.Data >> (8 * lane)) & 0xFF);
            if (pci != isa) { m.DataOk = false; m.Why = "ISA " + isa.ToString("X2") + ", PCI " + pci.ToString("X2"); }
        }
        // each DMA strobe and the memory cycle the IT8888 did for it
        public static List<Match> Dma(Isa isa, List<PciCycle> req)
        {
            List<Match> o = new List<Match>();
            int from = 0; List<PciCycle> mine = new List<PciCycle>();
            foreach (PciCycle p in req) if (p.ByIt8888 && (Want(p.Cmd) == "MEMR" || Want(p.Cmd) == "MEMW")) mine.Add(p);
            foreach (IsaCycle c in isa.Cycles)
            {
                if (c.Class != "DMA" || c.Kind[0] != 'I') continue;
                Match m = new Match(); m.I = c; o.Add(m);
                string want = c.Kind == "IOW" ? "MEMR" : "MEMW";
                for (int k = from; k < mine.Count; k++)
                {
                    PciCycle p = mine[k];
                    if (Want(p.Cmd) != want || p.End < c.T - 1500) continue;
                    if (p.First > c.T + c.Width + 1500) break;
                    m.P = p; from = k + 1; break;
                }
                if (m.P == null) { m.Why = "no PCI memory cycle for it"; continue; }
                if (!m.P.Done) { m.Why = "the PCI side never took the data"; continue; }
                int lane = -1; for (int b = 0; b < 4; b++) if (((m.P.Be >> b) & 1) == 0) { lane = b; break; }
                if (lane < 0) { m.Why = "no byte enabled"; continue; }
                m.DataOk = true; Byte(m, lane, c.SD & 0xFF);
                if (c.Dack >= 5) Byte(m, lane + 1 > 3 ? 3 : lane + 1, (c.SD >> 8) & 0xFF);
            }
            return o;
        }
    }

    static class Csv
    {
        public static List<string[]> Read(string path, int min)
        {
            List<string[]> o = new List<string[]>();
            using (StreamReader r = new StreamReader(path))
            {
                string l;
                while ((l = r.ReadLine()) != null)
                {
                    string[] f = l.Trim().Split(',');
                    if (f.Length == 1 && f[0] == "") continue;
                    long t; if (f.Length < min || !long.TryParse(f[f.Length - 1], out t)) { if (o.Count == 0) continue; throw new Exception("line " + (o.Count + 1) + " of " + Path.GetFileName(path) + " is not a sample: " + l); }
                    o.Add(f);
                }
            }
            if (o.Count < 100) throw new Exception(Path.GetFileName(path) + " has only " + o.Count + " samples");
            return o;
        }
        public static int Hex(string s) { return int.Parse(s, NumberStyles.HexNumber, CultureInfo.InvariantCulture); }
        public static double Ns(string s) { return long.Parse(s, CultureInfo.InvariantCulture) / 1000.0; }
        // mean time between rising edges, 0 = it does not run
        public static double Period(int[] v, int bit, double[] t)
        {
            int first = -1, last = -1, k = 0;
            for (int i = 1; i < v.Length; i++) if (((v[i] >> bit) & 1) == 1 && ((v[i - 1] >> bit) & 1) == 0) { if (first < 0) first = i; else k++; last = i; }
            return k > 0 ? (t[last] - t[first]) / k : 0;
        }
    }
}
