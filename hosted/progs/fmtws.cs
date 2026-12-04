using System;
class T {
    static void Main() {
        string[] fs = { "{0, -6}", "{0,-6}", "{0 ,-6}", "{ 0}", "{0 }", "{0 :D3}", "{0,-6 }", "{0, 6}", "{0,6}", "{0: D3}", "{ 0 , -6 : D3 }", "{0:abc}", "{0:Q2}", "{0:Q}", "{0:abc0}", "{0:|}", "{0: }", "{0:x}{0:X}", "{0:(###)}" };
        object[] vals = { 42, -42, 0, 7 };
        foreach (var f in fs) {
            try { Console.Write("[" + f + "]=<" + String.Format(f, 42) + "> <" + String.Format(f, -42) + "> <" + String.Format(f, 0) + ">\n"); }
            catch (Exception e) { Console.Write("[" + f + "]=threw " + e.GetType().Name + "\n"); }
        }
    }
}