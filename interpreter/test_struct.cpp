#include <iostream>
#include <string>
#include "core/data/struct.cpp"

int main() {
    const char* args[] = {"struct", "Point", "x:int", "y:int"};
    void* p = structNew(args, 4);

    if (p) {
        structSetInt(p, "Point", "x", 10);
        structSetInt(p, "Point", "y", 20);
        int x = structGetInt(p, "Point", "x");
        int y = structGetInt(p, "Point", "y");
        std::cout << "Point{x=" << x << ", y=" << y << "}" << std::endl;

        const char* args2[] = {"struct", "Person", "name:str", "age:int"};
        void* person = structNew(args2, 4);

        if (person) {
            structSetPtr(person, "Person", "name", (void*)"Alice");
            structSetInt(person, "Person", "age", 25);
            const char* name = (const char*)structGetPtr(person, "Person", "name");
            int age = structGetInt(person, "Person", "age");
            std::cout << "Person{name=" << name << ", age=" << age << "}" << std::endl;
            
            structDelete(person);
        }
        
        structDelete(p);
    }

    return 0;
}
