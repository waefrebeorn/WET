using System;
class T {
    static void H(string s) { Console.WriteLine("[" + s.Length + "]=" + s.GetHashCode()); }
    static void Main() {
        H(""); H("a"); H("ab"); H("abc"); H("abcd"); H("joe bob"); H("main street");
        H("hello world"); H("GetIndexError_Null");
        H("the quick brown fox jumps over the lazy dog");
        H("\u00e9\u4e2d\u6587");
    }
}