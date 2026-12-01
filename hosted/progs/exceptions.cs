using System;
class Program {
    static int Inner(int x) { if (x < 0) throw new ArgumentOutOfRangeException("x"); return x * 2; }
    static int Middle(int x) { return Inner(x) + 1; }
    static void Main() {
        int ok = 0, bad = 0;
        for (int i = 3; i > -3; i--) {
            try { ok += Middle(i); }
            catch (ArgumentOutOfRangeException) { bad++; }
            finally { ok++; }
        }
        Console.WriteLine("ok=" + ok.ToString() + " bad=" + bad.ToString());
        try { try { throw new Exception("a"); } finally { Console.WriteLine("finally1"); } }
        catch (Exception e) { Console.WriteLine("caught " + e.Message); }
    }
}
