using System;
class C { public string M() { return "M!"; } public int V = 5; }
public class Test {
    static string S() { return "s"; }
    public static int Main() {
        C c = new C();
        Func<string> f = c.M;
        object t = f.Target; Console.WriteLine("inst_target=" + (t == null ? "null" : t.GetType().Name + ":" + t.ToString()) + " same=" + object.ReferenceEquals(t, c));
        Func<string> g = S;
        Console.WriteLine("static_target_null=" + (g.Target == null));
        Console.WriteLine("before=" + f() + " after_target_same=" + object.ReferenceEquals(f.Target, c));
        return 0;
    }
}