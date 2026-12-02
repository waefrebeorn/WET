using System;
/* `"" + null` is empty and `"" + 0` is "0": the only thing that separates them is the call site's
 * DECLARED parameter type, because `ldnull` pushes a zero too. String.Concat's params form names
 * ONE parameter (`object[]`), so the element type must come from that parameter's type. */
class P {
  static T Def<T>() { return default(T); }
  static void Main() {
    object o = null;
    Console.WriteLine("[" + o + "]");
    string s = null;
    Console.WriteLine("[" + s + "]");
    object b = Def<string>();
    Console.WriteLine("[" + b + "]");
    Console.WriteLine("[" + 0 + "]");
    Console.WriteLine("[" + 0.0 + "]");
    Console.WriteLine("[" + (int?)null + "]");
    Console.WriteLine("[" + (int?)7 + "]");
    Console.WriteLine(string.Concat(new object[] { null, "x", 1, null }));
    Console.WriteLine(string.Concat(null, null) == "");
  }
}
