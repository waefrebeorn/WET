using System;
/* `!T` is the enclosing TYPE's argument and `!!T` the METHOD's own, and the two frames must not
 * be confused when a nested generic type is in play: C<X,Y>::bar reached through Q<A,B> names
 * int/string for X/Y and float/string for the method's own A/B. */
class C<X, Y> {
  public class Q<A, B> {
    public void apply(C<X, Y> t) { t.bar<A, B>(); }
  }
  public void foo<A, B>() { new Q<A, B>().apply(this); }
  public void bar<A, B>() {
    Console.WriteLine(typeof(X) + " " + typeof(Y) + " " + typeof(A) + " " + typeof(B));
  }
}
class P {
  static void Use<T>(T x) { Console.WriteLine(typeof(T) + " " + typeof(T).Name); }
  static void Main() {
    C<int, string> c = new C<int, string>();
    c.foo<float, string>();
    Use(0.5);
    /* `Use(new C<int,string>.Q<string,byte>())` refuses: a CLOSED nested instantiation names
     * four arguments (the enclosing type's too) and the binding arrives as a VAR encoding this
     * runtime does not resolve there. Recorded in docs/net-parity.md, not asserted. */
  }
}
