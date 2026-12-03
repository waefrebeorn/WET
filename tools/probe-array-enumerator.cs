/* Ground truth for the ARRAY enumerator the CLR hands out from
 * IEnumerable<T>.GetEnumerator on a SZARRAY (SZArrayHelper's SZGenericArrayEnumerator<T>).
 * Build/run with the reference desktop CLR and keep the output as the oracle:
 *   csc /nologo /o tools/probe-array-enumerator.cs && ./tools/probe-array-enumerator.exe
 */
using System; using System.Collections; using System.Collections.Generic;
class P {
  static void T(string n, Func<object> f) {
    string r;
    try { object o = f(); r = o == null ? "null" : o.ToString(); }
    catch (Exception e) { r = "throws " + e.GetType().Name; }
    Console.WriteLine(n.PadRight(46) + " = " + r);
  }
  static void Main() {
    int[] a = { 10, 20, 30 };
    IEnumerator<int> e = ((IEnumerable<int>)a).GetEnumerator();
    Console.WriteLine("type = " + e.GetType().FullName);
    T("Current before MoveNext", () => e.Current);
    T("MoveNext #1", () => e.MoveNext());
    T("Current after #1", () => e.Current);
    T("MoveNext #2", () => e.MoveNext());
    T("Current after #2", () => e.Current);
    T("MoveNext #3", () => e.MoveNext());
    T("Current after end", () => e.Current);
    T("MoveNext after end", () => e.MoveNext());
    T("Reset", () => { e.Reset(); return "ok"; });
    T("Current after Reset", () => e.Current);
    T("MoveNext after Reset", () => e.MoveNext());
    IEnumerator ne = ((IEnumerable)a).GetEnumerator();
    Console.WriteLine("nongeneric type = " + ne.GetType().FullName);
    T("nongeneric Current before", () => ne.Current);
    T("nongeneric MoveNext", () => ne.MoveNext());
    T("nongeneric Current", () => ne.Current);
    string[] s = { "x" };
    T("string[] Current", () => ((IEnumerable<string>)s).GetEnumerator().MoveNext());
    int[] empty = new int[0];
    T("empty MoveNext", () => ((IEnumerable<int>)empty).GetEnumerator().MoveNext());
    T("foreach count", () => { int n = 0; foreach (int v in a) n += v; return n; });
  }
}