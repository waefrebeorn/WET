using System;
public static class Rocks {
    public static string Test_1(this string t) { return t + ":"; }
}
public class Test {
    delegate string D();
    public static int Main() {
        string s = "jaj";
        D d = s.Test_1;
        object tg = d.Target;
        Console.WriteLine("target_null=" + (tg == null));
        Console.WriteLine("target=" + tg);
        Console.WriteLine("target_type=" + (tg == null ? "null" : tg.GetType().Name));
        Console.WriteLine("cast=" + (tg is string));
        Console.WriteLine("res=" + d());
        return 0;
    }
}