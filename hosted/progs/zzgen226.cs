using System;
using System.Linq;
class C {
    static void Thrower() { throw new InvalidOperationException("bang"); }
    static bool Middle() {
        try { Thrower(); return true; }
        catch (Exception e) { Console.WriteLine(e.ToString()); return false; }
    }
    static int Main() {
        var q = from x in new[]{1} select Middle();
        int f = q.Count(a => !a);
        Console.WriteLine("failures=" + f);
        return f;
    }
}
