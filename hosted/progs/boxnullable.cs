using System;
/* A box of a nullable is a box of its INNER value, so the box's TYPE is the inner type. Left
 * untyped it printed as nothing: `byte? - enum` promotes to `E?`, and the CLR prints the member
 * name. Also a lifted arithmetic result is a nullable whose value is the inner int. */
enum E { V, W }
struct S { public int n; public override string ToString() { return "S(" + n + ")"; } }
class P {
  static void Main() {
    byte? foo = 0;
    E e = 0;
    var res = foo - e;
    Console.WriteLine(res);
    var res2 = e - foo;
    Console.WriteLine(res2);
    int? i = 5;
    object o = i;
    Console.WriteLine(o + " " + (o is int) + " " + o.GetType().Name);
    int? none = null;
    object n = none;
    /* The bracketed text is left out: `"" + <null>` needs the call site's declared parameter
     * type, which is not recorded for every String.Concat call (docs/net-parity.md). */
    Console.WriteLine((n == null).ToString());
    S tmp = new S();
    tmp.n = 3;
    S? s = tmp;
    object so = s;
    Console.WriteLine(so);
    Console.WriteLine(s);
  }
}
