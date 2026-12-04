using System;
using System.Linq;
using System.Collections.Generic;
class It<R> : IEnumerable<R> {
    IEnumerable<string> src; Func<string, R> f;
    public It(IEnumerable<string> s, Func<string, R> fn) { src = s; f = fn; }
    public IEnumerator<R> GetEnumerator() { foreach (var x in src) yield return f(x); }
    System.Collections.IEnumerator System.Collections.IEnumerable.GetEnumerator() { return GetEnumerator(); }
}
class T {
    static IEnumerable<R> Sel<A, R>(IEnumerable<A> src, Func<A, R> f) {
        foreach (var a in src) yield return f(a);
    }
    static void Main() {
        var src = new[] { "c", "a", "b" };
        var ord = src.OrderBy(x => x);
        Console.WriteLine("mine_int=" + string.Join(",", new It<int>(ord, x => (int)x[0]).ToArray()));
        Console.WriteLine("mine_str=" + string.Join(",", new It<string>(ord, x => x).ToArray()));
        Console.WriteLine("gen_int=" + string.Join(",", Sel(ord, x => (int)x[0]).ToArray()));
        Console.WriteLine("gen_str=" + string.Join(",", Sel(ord, x => x).ToArray()));
        Console.WriteLine("direct_int=" + string.Join(",", Sel(src, x => (int)x[0]).ToArray()));
    }
}