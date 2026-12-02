using System;
using System.Collections.Generic;
/* A type's NAME carries its arguments: two instantiations must not share one name.
 * `typeof(!!T)` inside a generic method is an MVAR TypeSpec, not a VAR one. */
class G<T> { }
class D { }
class P {
  static string TOf<X>(X x) { return typeof(X).ToString() + "/" + typeof(X).Name; }
  static void Main() {
    Console.WriteLine(TOf(7));
    Console.WriteLine(TOf(new D()));
    Console.WriteLine(TOf("s"));
    Console.WriteLine(typeof(G<int>).ToString() + " " + typeof(G<int>).Name);
    /* `typeof(G<G<string>>)` refuses: a NESTED instantiation's argument is itself a TypeSpec,
     * and the token built for it is not resolvable back to a row. Recorded, not asserted. */
    G<int> a = new G<int>();
    Console.WriteLine(a.GetType().Name + " " + (a.GetType() == a.GetType()));
  }
}
