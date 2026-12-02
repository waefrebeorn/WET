// The everyday surface in one program: List, Array, Dictionary, HashSet, Queue, Stack, LINQ,
// strings, StringBuilder, Math, nullables, conversions and composite formatting. Every line was
// checked against the desktop CLR, and each one named a place where a host service was missing or
// -- worse -- silently wrong.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;

class Program {
  static void Main() {
    var list = new List<int> { 5, 3, 9, 1 };
    list.Add(7); list.Remove(3); list.Insert(1, 4); list.Sort();
    Console.WriteLine("list=[" + string.Join(",", list) + "|" + list.Count + "|" + list.IndexOf(9) + "|" + list.Contains(11) + "]");
    Console.WriteLine("find=[" + list.Find(x => x > 5) + "|" + list.FindIndex(x => x > 5) + "|" + list.Exists(x => x == 1) + "]");
    var arr = list.ToArray();
    Array.Sort(arr); Array.Reverse(arr);
    Console.WriteLine("arr=[" + string.Join(",", arr) + "|" + Array.BinarySearch(arr, 5) + "]");
    var dict = new Dictionary<string,int>();
    dict["a"] = 1; dict["b"] = 2; dict["a"] = 3;
    Console.WriteLine("dict=[" + dict.Count + "|" + dict["a"] + "|" + (dict.ContainsKey("b") ? 1 : 0) + "]");
    foreach (var kv in dict) Console.Write(kv.Key + "=" + kv.Value + ";");
    Console.WriteLine();
    var hs = new HashSet<int> { 1, 2, 2, 3 };
    Console.WriteLine("hs=[" + hs.Count + "|" + hs.Contains(2) + "]");
    var q = new Queue<string>(); q.Enqueue("x"); q.Enqueue("y");
    var st = new Stack<string>(); st.Push("p"); st.Push("q");
    Console.WriteLine("q=[" + q.Dequeue() + "|" + q.Count + "|" + st.Pop() + "|" + st.Peek() + "]");
    var sqrt = list.Where(x => x % 2 == 1).Select(x => x * x).ToList();
    Console.WriteLine("linq=[" + string.Join("-", sqrt) + "|" + list.Sum() + "|" + list.Max() + "|" + list.Average() + "]");
    Console.WriteLine("linq2=[" + list.OrderByDescending(x => x).First() + "|" + list.Any(x => x > 8) + "|" + list.All(x => x > 0) + "]");
    string s = "  Hello, World  ";
    Console.WriteLine("str=[" + s.Trim() + "|" + s.Trim().Length + "|" + s.ToUpperInvariant() + "|" + s.Replace("o","0") + "]");
    Console.WriteLine("str2=[" + "a,b,,c".Split(',').Length + "|" + string.Join("+", "a,b,,c".Split(',')) + "|" + "abc".PadLeft(5,'-') + "]");
    Console.WriteLine("str3=[" + "hello".IndexOf('l') + "|" + "hello".Substring(1,3) + "|" + "hello".StartsWith("he") + "|" + "hello".EndsWith("lo") + "]");
    Console.WriteLine("str4=[" + string.IsNullOrEmpty("") + "|" + string.IsNullOrWhiteSpace("  ") + "|" + "abc".CompareTo("abd") + "|" + string.Compare("a","b") + "]");
    Console.WriteLine("str5=[" + char.IsDigit('5') + "|" + char.ToUpperInvariant('a') + "|" + (int)'A' + "|" + "x".Equals("X", StringComparison.OrdinalIgnoreCase) + "]");
    var sb = new StringBuilder();
    sb.Append("wu").Append('b').Append(42).AppendLine("!");
    sb.Insert(0, "["); sb.Replace("42", "7");
    Console.WriteLine("sb=[" + sb.ToString().TrimEnd() + "|" + sb.Length + "]");
    Console.WriteLine("math=[" + Math.Max(3,7) + "|" + Math.Round(2.567, 2) + "|" + Math.Abs(-5) + "|" + Math.Sqrt(16) + "|" + (int)Math.Pow(2,10) + "]");
    int? n = null;
    Console.WriteLine("null=[" + (n ?? -1) + "|" + n.HasValue + "|" + (n.HasValue ? n.Value : 0) + "]");
    Console.WriteLine("conv=[" + int.Parse("42") + "|" + 42.ToString("X") + "|" + 255.ToString("x4") + "|" + bool.Parse("true") + "]");
    Console.WriteLine("fmt=[" + string.Format("{0,5}|{1,-5}|{2:F2}", 42, "ab", 3.14159) + "]");
  }
}
