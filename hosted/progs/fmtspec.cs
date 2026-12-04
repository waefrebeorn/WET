using System;
class T {
    static void Main() {
        string[] fs = { "{0:Q2}", "{0:Q}", "{0:abc0}", "{0:z9}", "{0:Db}", "{0:0}", "{0:#}" };
        foreach (var f in fs) {
            try { Console.Write("[" + f + "]=<" + String.Format(f, 42) + "> <" + String.Format(f, -42) + ">\n"); }
            catch (Exception e) { Console.Write("[" + f + "]=threw " + e.GetType().Name + "\n"); }
        }
    }
}