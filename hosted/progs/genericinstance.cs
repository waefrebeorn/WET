// An object built from a TypeSpec remembers that TypeSpec's arguments, and an interface-typed
// receiver is the case that shows why it must: the call site names IW, so it carries no
// instantiation, and `typeof(T)` inside W<int>::Who has to get `int` from the OBJECT.
using System;
using System.Collections.Generic;

interface IW { string Who(); int Biggest(); }
class W<T> : IW {
  T[] a;
  public W(T[] xs) { a = xs; }
  public string Who() { return typeof(T).Name + "/" + a.Length; }
  public int Biggest() { var c = Comparer<T>.Default; int k = 0; for (int i = 1; i < a.Length; i++) if (c.Compare(a[i], a[k]) > 0) k = i; return k; }
}
class Program {
  static void Main() {
    IW w = new W<int>(new int[] { 4, 9, 2 });
    Console.WriteLine("who=" + w.Who());
    Console.WriteLine("big=" + w.Biggest());
    IW s = new W<string>(new string[] { "a", "c", "b" });
    Console.WriteLine("big2=" + s.Biggest());
  }
}
