using System;
using System.Reflection;
/* A flags decomposition considers EVERY literal, largest value down, and emits ascending. An exact
 * match does not shortcut it: MethodAttributes.Public alone answers "PrivateScope, Public", because
 * MethodAttributes declares TWO zero-valued literals and the framework's loop only breaks at the
 * lower one. A user enum with a single zero name does not show that. */
[Flags] enum G { Zero = 0, A = 1, B = 2, AB = 3, C = 4, All = 7 }
class P {
  static void Main() {
    Console.WriteLine(((G)3).ToString());
    Console.WriteLine(((G)7).ToString());
    Console.WriteLine(((G)6).ToString());
    Console.WriteLine(((G)0).ToString());
    Console.WriteLine(((G)5).ToString());
    Console.WriteLine(MethodAttributes.Public);
    Console.WriteLine((MethodAttributes)0x86);
    Console.WriteLine(((MethodAttributes)0).ToString());
    Console.WriteLine((MethodAttributes)1);
    Console.WriteLine(((G)6).ToString("F"));
    Console.WriteLine(((G)6).ToString("D"));
    Console.WriteLine(((G)6).ToString("X"));
  }
}
