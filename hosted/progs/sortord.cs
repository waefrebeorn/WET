using System;
using System.Collections.Generic;
using System.Linq;
class T {
    static void P(string l, object v) { Console.WriteLine(l + "=" + v); }
    static void Main() {
        P("cmp_er_te", Math.Sign(Comparer<string>.Default.Compare("GetIndexError_Null", "GetIndexTest")));
        P("cmp_a_ab", Math.Sign(Comparer<string>.Default.Compare("a", "ab")));
        P("cmp_b_A", Math.Sign(Comparer<string>.Default.Compare("b", "A")));
        P("cmp_a_A", Math.Sign(Comparer<string>.Default.Compare("a", "A")));
        P("ct_er_te", Math.Sign("GetIndexError_Null".CompareTo("GetIndexTest")));
        P("sc_er_te", Math.Sign(String.Compare("GetIndexError_Null", "GetIndexTest")));
        P("ord_er_te", Math.Sign(String.CompareOrdinal("GetIndexError_Null", "GetIndexTest")));
        var arr = new[] { "GetIndexTest", "GetIndexError_Null", "InvokeTest", "InvokeMember", "IsEvent" };
        P("sort", String.Join(" ", arr.OrderBy(x => x).ToArray()));
        P("sortdef", String.Join(" ", arr.OrderBy(x => x, Comparer<string>.Default).ToArray()));
        P("ordbyself", String.Join(" ", arr.OrderBy(x => x.Length).ToArray()));
    }
}