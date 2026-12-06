# Refused and differing fixtures, one module per case

Generated from gate run `g148`: corpus 546 = 505 same / 4 differ / 34 refused / 3 excluded;
suite 93 = 92 same / 0 differ / 0 refused / 1 excluded.

Every case has its own directory under `cases/<module>/<fixture>/case.md` with the exact gate
line, the reproduce commands for both sides, and the four checkpoints (symptom named, first wrong
value measured, fix site identified, gate delta recorded). Nothing is asserted here that was not
measured; the gate line IS the measurement.

Run one case both ways:

```sh
sh cases/run-case.sh dtest-005
```

Run every case and collect a pass/fail table:

```sh
sh cases/run-all.sh
```

## Index

| module | fixture | status | gate line |
|---|---|---|---|
| M-DLR | dtest-001 | REFUSED | stack: 0(img0) |
| M-DLR | dtest-005 | REFUSED | stack: 0(img0) 4(img0) 2611(img2) 2608(img2) 2612(img2) 2613(img2) |
| M-DLR | dtest-008 | REFUSED | stack: 0(img0) 8(img0) 4(img0) 2611(img2) 2608(img2) 2612(img2) 2613(img2) |
| M-DLR | dtest-011 | REFUSED | stack: 0(img0) 7(img0) 6(img0) 2611(img2) 2608(img2) 2612(img2) 2613(img2) |
| M-DLR | dtest-035 | REFUSED | stack: 0(img0) 9(img0) 2611(img2) 2608(img2) 2612(img2) 2613(img2) |
| M-DLR | dtest-050 | REFUSED | stack: 0(img0) 6(img0) 2611(img2) 2608(img2) 2612(img2) 2613(img2) |
| M-DLR | dtest-collectioninit-01 | REFUSED | stack: 0(img0) 1(img0) 2611(img2) 2608(img2) 2612(img2) 2613(img2) |
| M-DLR | gtest-linq-23 | REFUSED | stack: 0(img0) 8(img0) 2930(img2) 15086(img1) 7439(img2) 3109(img2) 3110(img2) 3114(img2)  |
| M-EMIT | gtest-etree-03 | REFUSED | REFUSED: GetDeclaringType on something that is not a method handle this runtime made (kind |
| M-EMIT | gtest-etree-04 | REFUSED | stack: 0(img0) |
| M-EMIT | gtest-etree-05 | REFUSED | REFUSED: GetDeclaringType on something that is not a method handle this runtime made (kind |
| M-EMIT | gtest-etree-08 | REFUSED | stack: 0(img0) 3(img0) |
| M-EMIT | gtest-etree-20 | REFUSED | REFUSED: GetDeclaringType on something that is not a method handle this runtime made (kind |
| M-EMIT | gtest-etree-27 | REFUSED | stack: 0(img0) 8(img0) |
| M-NATIVE | gtest-186 | REFUSED | REFUSED: method row 69 (CreateFile) has no body: it is abstract or native (InternalCall),  |
| M-NATIVE | test-74 | REFUSED | REFUSED: method row 69 (CreateFile) has no body: it is abstract or native (InternalCall),  |
| M-NATIVE | gtest-349 | REFUSED | REFUSED: method row 4720 (GetStubIfNeeded) has no body: it is abstract or native (Internal |
| M-NATIVE | test-19 | REFUSED | REFUSED: method row 15711 (SetStart) has no body: it is abstract or native (InternalCall), |
| M-NATIVE | test-397 | REFUSED | REFUSED: method row 661 (InternalCreate) has no body: it is abstract or native (InternalCa |
| M-NATIVE | test-567 | REFUSED | REFUSED: dispatch found the method but it has no IL body (abstract or native) |
| M-GENERIC | dtest-046 | REFUSED | REFUSED: MakeGenericMethod with a nested generic argument: not modelled |
| M-GENERIC | test-269 | REFUSED | REFUSED: call to member 'AddABunchOfInts' names a type token kind 0x06 (a generic instanti |
| M-GENERIC | gtest-453 | REFUSED | REFUSED: constrained. !!T: the in-flight binding names a type this interpreter cannot reso |
| M-GENERIC | test-anon-143 | REFUSED | REFUSED: ldtoken of a type parameter with no binding in flight: this runtime resolves a ge |
| M-DELEGATE | test-26 | REFUSED | REFUSED: method row 8 (Invoke) has no body: it is abstract or native (InternalCall), so th |
| M-DELEGATE | gtest-lambda-31 | REFUSED | REFUSED: call: the method could not be resolved and the receiver names no type |
| M-ASYNC | test-async-01 | REFUSED | REFUSED: WaitForSingleObject(INFINITE) on an event that is not signalled: only another thr |
| M-ASYNC | test-async-07 | REFUSED | stack: 0(img0) 1(img0) 5(img0) |
| M-ASYNC | test-async-23 | REFUSED | REFUSED: WaitForSingleObject(INFINITE) on an event that is not signalled: only another thr |
| M-ASYNC | test-async-26 | REFUSED | REFUSED: Result of a task built by mscorlib that has not completed |
| M-ASYNC | test-async-55 | REFUSED | REFUSED: ldind on a value that is not a managed pointer (kind=4 ek=0x00 type_row=0 img=-1  |
| M-MISC | test-811 | REFUSED | REFUSED: typed references (mkrefany) are not modelled |
| M-MISC | test-230 | REFUSED | stack: 0(img0) |
| M-MISC | test-anon-172 | REFUSED | stack: 0(img0) 1(img0) 19002(img1) |
| M-DIFFER | dtest-007 | DIFFER | line 1: CLR "Running test GetIndexError_Null       OK", interpreter "Running test GetIndex |
| M-DIFFER | gtest-iter-14 | DIFFER | line 2: CLR "346948956", interpreter "-1101417512" |
| M-DIFFER | test-437 | DIFFER | line 3: CLR "a", interpreter "c" |
| M-DIFFER | test-async-02 | DIFFER | line 2: CLR "a", interpreter "[main returned 1]" |
