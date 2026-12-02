using System;
/* `box !T` where T is bound to a CLASS is the identity, and the array element of a `T[]` is a
 * reference whose default is null. Both were wrong together: the box wrapped a null into a real
 * object, so `t[0] == null` answered False and printing the element printed the type's ToString. */
class X { public override string ToString() { return "X()"; } }
class G<T> {
  T[] t;
  public G(int n) { t = new T[n]; for (int i = 0; i < n; i++) t[i] = default(T); }
  public T Get() { return t[0]; }
  public bool IsNull() { return t[0] == null; }
  public object Boxed() { return t[0]; }
  public void Put(T v) { t[0] = v; }
}
class P {
  static void Main() {
    G<X> a = new G<X>(2);
    /* The bracketed text is left out on purpose: `"" + <a null from a generic call>` needs the
     * call site's declared parameter type, which is not recorded for a call whose signature is
     * still unresolved. The null QUESTION is what this fixture holds. */
    Console.WriteLine("class null: " + a.IsNull() + " " + (a.Boxed() == null));
    a.Put(new X());
    Console.WriteLine("after put: " + a.IsNull() + " " + a.Get());
    G<string> b = new G<string>(2);
    Console.WriteLine("string null: " + b.IsNull() + " " + (b.Boxed() == null));
    G<int> c = new G<int>(2);
    Console.WriteLine("int: " + c.Get() + " null: " + c.IsNull());
    /* A struct's default prints through its own ToString, which is a separate gap
     * (IntPtr's answers "0"); this fixture holds the class-and-reference question only. */
  }
}
