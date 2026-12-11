using System;
interface IA<T> { }
class G<U, V> : IA<G<short, V>> { }
interface IB<out T> { }
class Multi : IB<string>, IB<object> { }
class X {
    static void Show (string tag, bool b) { Console.WriteLine (tag + "=" + b); }
    public static void Main () {
        object p = new G<long, short> ();
        Show ("pIA-Gss", p is IA<G<string, string>>);
        Show ("pIA-Gls", p is IA<G<long, short>>);
        Show ("pIA-Gshortshort", p is IA<G<short, short>>);
        object arr = new int[3];
        Show ("intarr-bytearr", arr is byte[]);
        Show ("intarr-intarr", arr is int[]);
        Show ("intarr-objarr", arr is object[]);
        object sarr = new string[2];
        Show ("strarr-objarr", sarr is object[]);
        Show ("strarr-IA", sarr is IA<string>);
    }
}
