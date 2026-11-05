#include "control_plane/control_plane_client.hpp"

int main(){
    ControlPlaneClient client{
        "localhost:50051"
    };

    if(!client.register_proxy("proxy-1")){
        return 1;
    }

    return 0;
}