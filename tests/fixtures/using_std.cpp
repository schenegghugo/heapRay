// With using namespace std: which names come from std? (std_names_tests)
#include <algorithm>
#include <iostream>
#include <string>
#include <vector>
using namespace std;   // "using namespace std;" in a comment is not one

int main() {
    vector<int> v = {3, 1, 2};
    string s = "count";
    int count = 0;
    sort(v.begin(), v.end());
    for (int x : v) {
        cout << x << endl;
        ++count;
    }
    cout << s << max(1, 2) << endl;
    vector<string> w;
    return count + int(w.size());
}
