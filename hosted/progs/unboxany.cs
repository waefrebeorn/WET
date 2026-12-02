using System;
/* `(T)o` for an unconstrained T is `unbox.any`, which is TWO instructions in one: on a value type
 * it is unbox+ldobj, on a REFERENCE type it is castclass. This program is the differential -- every
 * line is a different reading of the same opcode. */
class P {
  static string F<T>(object o) {
    try { T v = (T)o; object b = v; return b == null ? "null" : b.ToString(); }
    catch (InvalidCastException) { return "ICE"; }
  }
  static void Main() {
    object s = "text";
    Console.WriteLine(F<string>(s));
    Console.WriteLine(F<object>(s));
    Console.WriteLine(F<int>(5));
    Console.WriteLine(F<int>(s));
    Console.WriteLine(F<string>(null));
    object ib = 7;
    Console.WriteLine(F<int>(ib));
    Console.WriteLine(F<long>(ib));
  }
}
