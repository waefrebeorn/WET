using System;
using System.Collections.Generic;

// The collections a program actually reaches for, in the order a program reaches for them. Every
// line is compared against the desktop CLR: List<T> growth and ordering, Predicate<T> callbacks,
// the array statics, Dictionary's key overwrite, HashSet's de-duplication, and the two ends of
// Queue and Stack.
class Program
{
    static void Main()
    {
        var list = new List<int> { 5, 3, 9, 1 };
        list.Add(7); list.Remove(3); list.Insert(1, 4); list.Sort();
        Console.WriteLine("list=[" + string.Join(",", list) + "|" + list.Count + "|" +
                          list.IndexOf(9) + "|" + list.Contains(11) + "]");

        // A Predicate<T> is a delegate handed to the list, so the callback runs on the list's own
        // loop rather than in the caller's frame.
        Console.WriteLine("find=[" + list.Find(x => x > 5) + "|" + list.FindIndex(x => x > 5) +
                          "|" + list.Exists(x => x == 1) + "]");

        // ToArray copies out; the Array statics sort in place and search the sorted form.
        var arr = list.ToArray();
        Array.Sort(arr); Array.Reverse(arr);
        Console.WriteLine("arr=[" + string.Join(",", arr) + "|" + Array.BinarySearch(arr, 5) + "]");

        // Dictionary: the indexer overwrites, so three assignments leave two keys.
        var dict = new Dictionary<string, int>();
        dict["a"] = 1; dict["b"] = 2; dict["a"] = 3;
        Console.WriteLine("dict=[" + dict.Count + "|" + dict["a"] + "|" +
                          (dict.ContainsKey("b") ? 1 : 0) + "]");
        foreach (var kv in dict) Console.Write(kv.Key + "=" + kv.Value + ";");
        Console.WriteLine();

        // A HashSet drops the duplicate at insertion, not at read.
        var hs = new HashSet<int> { 1, 2, 2, 3 };
        Console.WriteLine("hs=[" + hs.Count + "|" + hs.Contains(2) + "]");

        // Queue is FIFO from the front, Stack is LIFO from the top, and Peek changes neither.
        var q = new Queue<string>(); q.Enqueue("x"); q.Enqueue("y");
        var st = new Stack<string>(); st.Push("p"); st.Push("q");
        Console.WriteLine("q=[" + q.Dequeue() + "|" + q.Count + "|" + st.Pop() + "|" + st.Peek() + "]");
    }
}
