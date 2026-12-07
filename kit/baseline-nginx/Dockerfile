FROM nginx:1.27.5-alpine
COPY nginx.conf /etc/nginx/nginx.conf
COPY infer.js /etc/nginx/njs/infer.js
EXPOSE 8443/udp
CMD ["nginx", "-g", "daemon off;"]
