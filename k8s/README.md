# Local Kubernetes deployment

This uses a kind cluster with two worker nodes. The Kubernetes control plane is separate from the application control plane that publishes gRPC configuration. The backend Service exists for EndpointSlice discovery; the proxy connects directly to Pod IPs.

Install Docker Desktop, kind, kubectl and Cloud Provider KIND. On macOS Cloud Provider KIND requires elevated privileges; follow its installation and macOS instructions at https://github.com/kubernetes-sigs/cloud-provider-kind. Start it in a separate terminal and leave it running.

```sh
kind create cluster --name l4-proxy --config k8s/kind-config.yaml
kubectl --context kind-l4-proxy get nodes -o wide
docker build -f docker/backend.Dockerfile -t cpp-l4-backend:dev-1 .
docker build -f docker/control-plane.Dockerfile -t cpp-l4-control-plane:dev-1 .
docker build -f docker/proxy.Dockerfile -t cpp-l4-proxy:dev-1 .
kind load docker-image --name l4-proxy cpp-l4-backend:dev-1 cpp-l4-control-plane:dev-1 cpp-l4-proxy:dev-1
kubectl --context kind-l4-proxy apply -f k8s/namespace.yaml
kubectl --context kind-l4-proxy apply -f k8s/control-plane-rbac.yaml
kubectl --context kind-l4-proxy create -f k8s/control-plane-state.yaml
kubectl --context kind-l4-proxy apply -f k8s/backend-deployment.yaml -f k8s/backend-service.yaml -f k8s/control-plane-deployment.yaml -f k8s/control-plane-service.yaml -f k8s/proxy-deployment.yaml -f k8s/proxy-service.yaml
kubectl --context kind-l4-proxy -n l4-proxy get pods,services,endpointslices -o wide
```

Create the state ConfigMap only once. Do not reapply its initial version over live state or delete it while proxies retain configurations: proxy versions must stay monotonic across control-plane restarts. It holds automatically maintained versions and endpoint snapshots, not manually configured Pod IPs. This is a single-writer design; do not scale the application control-plane Deployment above one replica.

Cloud Provider KIND creates a load-balancer container with a Docker-published host port on macOS. Inspect `docker ps` and `docker port <kindccm-container>` for its mapping to TCP 8080; the host port can be ephemeral. Connect a TCP client to `localhost:<host-port>`. This is not a `kubectl port-forward`.

```sh
kubectl --context kind-l4-proxy -n l4-proxy get endpointslices -l kubernetes.io/service-name=backend -o yaml
kubectl --context kind-l4-proxy -n l4-proxy scale deployment/backend --replicas=4
kubectl --context kind-l4-proxy -n l4-proxy logs deployment/control-plane
kubectl --context kind-l4-proxy -n l4-proxy logs -l app=proxy --prefix=true
```

Changes are detected automatically after a bounded watch cycle. If there are no ready endpoints, new connections are closed; existing connections can finish. During API outages the last confirmed snapshot remains active. Each proxy keeps its own connection-derived health status; it is not shared across replicas.

For new code, rebuild and reload images. Prefer a new tag and update the manifests before applying them so the Deployment rolls out the new image. Native builds can enable discovery with `-DENABLE_KUBERNETES_DISCOVERY=ON` after installing libcurl and nlohmann-json development packages; discovery is disabled by default to preserve the existing native build dependencies.
